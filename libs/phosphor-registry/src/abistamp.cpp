// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRegistry/AbiStamp.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>

#include <link.h>

#include <cstring>
#include <string>
#include <vector>

namespace PhosphorRegistry {

namespace {

const QRegularExpression& repositoryPattern()
{
    static const QRegularExpression pattern(
        QRegularExpression::anchoredPattern(QStringLiteral("([A-Za-z0-9_.+-]+) ([0-9]+(?:\\.[0-9]+)*)")));
    return pattern;
}

/// "<repository> <version>" as one entry, or std::nullopt.
std::optional<RepositoryVersion> parseEntry(const QString& text, const QString& library)
{
    const QRegularExpressionMatch match = repositoryPattern().match(text);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    return RepositoryVersion{match.captured(1), QVersionNumber::fromString(match.captured(2)), library};
}

constexpr size_t alignUp(size_t value, size_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

/// The text of one repository note and the path of the object that holds it,
/// as raw bytes. The loader lock is held while they are collected, so they are
/// parsed only after dl_iterate_phdr returns.
struct RawNote
{
    std::string library;
    std::string text;
};

// The notes of one PT_NOTE segment, at @p begin with @p size bytes.
void readNotes(const char* begin, size_t size, size_t alignment, const char* library, std::vector<RawNote>& out)
{
    constexpr size_t ownerSize = sizeof(RepositoryNoteOwner);
    size_t offset = 0;
    while (offset <= size && size - offset >= sizeof(ElfW(Nhdr))) {
        ElfW(Nhdr) header;
        std::memcpy(&header, begin + offset, sizeof(header));
        const size_t nameAt = offset + sizeof(header);
        if (header.n_namesz > size - nameAt) {
            return;
        }
        if (header.n_type == RepositoryNoteType && header.n_namesz == ownerSize
            && std::memcmp(begin + nameAt, RepositoryNoteOwner, ownerSize) == 0 && header.n_descsz > 0) {
            // phosphor_install_targets() pads its note to 4 bytes, so its
            // descriptor follows the name at 4-byte padding in either walk.
            const size_t textAt = alignUp(nameAt + header.n_namesz, 4);
            if (textAt <= size && header.n_descsz <= size - textAt) {
                const char* text = begin + textAt;
                // The text ends at its terminating zero, or at the end of the
                // descriptor when it has none.
                out.push_back(RawNote{library, std::string(text, strnlen(text, header.n_descsz))});
            }
        }
        const size_t descAt = alignUp(nameAt + header.n_namesz, alignment);
        if (descAt > size || header.n_descsz > size - descAt) {
            return;
        }
        offset = alignUp(descAt + header.n_descsz, alignment);
    }
}

int collect(struct dl_phdr_info* info, size_t /*size*/, void* data)
{
    auto& out = *static_cast<std::vector<RawNote>*>(data);
    const char* const library = info->dlpi_name ? info->dlpi_name : "";
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) & segment = info->dlpi_phdr[i];
        if (segment.p_type != PT_NOTE) {
            continue;
        }
        // The notes of a segment are padded to 4 or 8 bytes. A segment can be
        // aligned to 8 bytes and still hold notes padded to 4: mold puts the
        // GNU property note (aligned to 8), the GNU build id and the
        // repository note (both padded to 4) in one segment. A walk with one
        // padding can then miss a note that the other padding reaches. So
        // the 4-byte walk comes first, and the 8-byte walk only when the
        // segment is aligned to 8 and the 4-byte walk found no repository
        // note. Either walk reads the text of a repository note at 4-byte
        // padding, which is how the note is written.
        const char* const begin = reinterpret_cast<const char*>(info->dlpi_addr + segment.p_vaddr);
        const size_t before = out.size();
        readNotes(begin, segment.p_memsz, 4, library, out);
        if (out.size() == before && segment.p_align == 8) {
            readNotes(begin, segment.p_memsz, 8, library, out);
        }
    }
    return 0;
}

} // namespace

QList<RepositoryVersion> loadedRepositories()
{
    std::vector<RawNote> notes;
    dl_iterate_phdr(collect, &notes);
    QList<RepositoryVersion> out;
    for (const RawNote& note : notes) {
        if (auto entry = parseEntry(QString::fromStdString(note.text), QFile::decodeName(note.library.c_str()))) {
            out.append(*entry);
        }
    }
    return out;
}

std::optional<QList<RepositoryVersion>> parseAbiStamp(const QJsonObject& pluginMetaData, QString* error)
{
    const auto fail = [error](const QString& reason) -> std::optional<QList<RepositoryVersion>> {
        if (error) {
            *error = reason;
        }
        return std::nullopt;
    };
    const QLatin1String key(AbiStampKey);
    const QJsonValue value = pluginMetaData.value(key);
    if (value.isUndefined()) {
        return fail(
            QStringLiteral("its metadata has no \"%1\" stamp; build it with phosphor_install_seam_plugin()").arg(key));
    }
    const QJsonArray entries = value.toArray();
    if (!value.isArray() || entries.isEmpty()) {
        return fail(QStringLiteral("its \"%1\" stamp is not a list of repositories").arg(key));
    }
    QList<RepositoryVersion> stamp;
    for (const QJsonValue& entryValue : entries) {
        const QString text = entryValue.toString();
        const std::optional<RepositoryVersion> entry = parseEntry(text, QString());
        if (!entryValue.isString() || !entry || entry->version.segmentCount() != 2) {
            return fail(QStringLiteral("its \"%1\" stamp has the entry \"%2\", which is not "
                                       "\"<repository> <major>.<minor>\"")
                            .arg(key, text));
        }
        for (const RepositoryVersion& earlier : std::as_const(stamp)) {
            if (earlier.repository == entry->repository) {
                return fail(QStringLiteral("its \"%1\" stamp names %2 more than once").arg(key, entry->repository));
            }
        }
        stamp.append(*entry);
    }
    return stamp;
}

QString abiMismatch(const QList<RepositoryVersion>& stamp, const QList<RepositoryVersion>& loaded)
{
    for (const RepositoryVersion& built : stamp) {
        for (const RepositoryVersion& present : loaded) {
            if (present.repository != built.repository) {
                continue;
            }
            if (present.version.majorVersion() != built.version.majorVersion()
                || present.version.minorVersion() != built.version.minorVersion()) {
                return QStringLiteral("it is built against %1 %2, and this process has %1 %3 loaded from %4")
                    .arg(built.repository, built.version.toString(), present.version.toString(),
                         present.library.isEmpty() ? QStringLiteral("the program") : present.library);
            }
        }
    }
    return QString();
}

} // namespace PhosphorRegistry
