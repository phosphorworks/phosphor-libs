// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/Fetch.h>
#include <PhosphorPackages/PackageIndex.h>
#include <PhosphorPackages/TreeHash.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringView>
#include <QVarLengthArray>
#include <QtGlobal>

#include <algorithm>
#include <utility>

namespace PhosphorPackages {

namespace {
constexpr int MaxEntries = 10000;
constexpr int MaxVersions = 256;
constexpr int MaxText = 512;

bool isHex(const QString& text, int length) noexcept
{
    if (length <= 0 || text.size() != length)
        return false;
    const QChar* data = text.constData();
    for (qsizetype i = 0; i < length; ++i) {
        const char16_t ch = data[i].unicode();
        if (!((ch >= u'0' && ch <= u'9') || (ch >= u'a' && ch <= u'f')))
            return false;
    }
    return true;
}

/// A character that changes the order or the lines in which text shows:
/// a control character, a bidirectional control, or a line or paragraph
/// separator.
bool hidesOrder(QChar c) noexcept
{
    const char16_t u = c.unicode();
    return u < 0x20 || u == 0x7f || (u >= 0x202a && u <= 0x202e) || (u >= 0x2066 && u <= 0x2069) || u == 0x200e
        || u == 0x200f || u == 0x061c || u == 0x2028 || u == 0x2029;
}

/// Extracts text of 1 to @p limit characters that shows as it reads.
bool extractValidText(const QJsonValue& value, int limit, QString& out)
{
    if (!value.isString())
        return false;
    QString s = value.toString();
    if (s.size() > limit)
        return false;
    bool hasNonSpace = false;
    for (const QChar c : std::as_const(s)) {
        if (hidesOrder(c))
            return false;
        if (!c.isSpace())
            hasNonSpace = true;
    }
    if (!hasNonSpace)
        return false;
    out = std::move(s);
    return true;
}
} // namespace

QString PackageIndex::sourceKey(const Source& source)
{
    return (source.kind == Source::Kind::Git ? QStringLiteral("git ") : QStringLiteral("archive ")) + source.url;
}

const IndexEntry* PackageIndex::entryFor(const Source& source) const
{
    const auto id = idBySource.constFind(sourceKey(source));
    if (id == idBySource.cend())
        return nullptr;
    const auto entry = packages.constFind(*id);
    return entry == packages.cend() ? nullptr : &*entry;
}

QString PackageIndex::parse(const QByteArray& json, const AppProfile& profile, PackageIndex& result, bool local)
{
    result = {};
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return QStringLiteral("the index is not a JSON object");
    const QJsonObject root = document.object();
    const QJsonValue indexVersion = root.value(QLatin1String("indexVersion"));
    if (!indexVersion.isDouble() || indexVersion.toDouble() != double(indexVersion.toInt()))
        return QStringLiteral("the index has no valid indexVersion. This version reads %1").arg(FormatVersion);
    if (indexVersion.toInt() != FormatVersion)
        return QStringLiteral("the index has indexVersion %1, and this version reads %2")
            .arg(indexVersion.toInt())
            .arg(FormatVersion);
    const QJsonObject packages = root.value(QLatin1String("packages")).toObject();
    if (packages.size() > MaxEntries)
        return QStringLiteral("the index has more than %1 packages").arg(MaxEntries);
    PackageIndex out;
    for (auto it = packages.begin(); it != packages.end(); ++it) {
        const QJsonObject fields = it.value().toObject();
        IndexEntry entry;
        entry.id = it.key();
        const QString shownId = entry.id.left(64);
        const auto bad = [&](const QString& field) {
            return QStringLiteral("the index entry %1 has no valid %2").arg(shownId, field);
        };
        if (!isPackageId(entry.id) || !it.value().isObject())
            return QStringLiteral("the index entry %1 is not a package").arg(shownId);
        entry.source = fields.value(QLatin1String("source")).toString();
        QString sourceError;
        const auto source = Source::parse(entry.source, &sourceError);
        if (!source)
            return QStringLiteral("the source of the index entry %1 is not valid: %2").arg(shownId, sourceError);
        if (source->local() && !local)
            return QStringLiteral("the index entry %1 names a local file. Only an index on this computer can do that")
                .arg(shownId);
        const QString key = sourceKey(*source);
        if (const auto twin = out.idBySource.constFind(key); twin != out.idBySource.cend())
            return QStringLiteral("the index entries %1 and %2 name the same source").arg(*twin, shownId);
        const QString kind = fields.value(QLatin1String("kind")).toString(QStringLiteral("package"));
        if (kind == QLatin1String("library"))
            entry.kind = Manifest::Kind::Library;
        else if (kind != QLatin1String("package"))
            return bad(QStringLiteral("kind"));
        if (!extractValidText(fields.value(QLatin1String("name")), 64, entry.name))
            return bad(QStringLiteral("name"));
        if (!extractValidText(fields.value(QLatin1String("description")), MaxText, entry.description))
            return bad(QStringLiteral("description"));
        const QJsonObject versions = fields.value(QLatin1String("versions")).toObject();
        if (versions.isEmpty() || versions.size() > MaxVersions)
            return QStringLiteral("the index entry %1 must have 1 to %2 versions").arg(shownId).arg(MaxVersions);
        const bool git = source->kind == Source::Kind::Git;
        for (auto v = versions.begin(); v != versions.end(); ++v) {
            const auto version = Version::parse(v.key());
            const QJsonObject pin = v.value().toObject();
            IndexVersion indexed;
            indexed.commit = pin.value(QLatin1String("commit")).toString();
            indexed.archiveSha256 = pin.value(QLatin1String("archiveSha256")).toString();
            indexed.tree = pin.value(QLatin1String("tree")).toString();
            if (!version || !isTreeHash(indexed.tree)
                || (git ? !isHex(indexed.commit, 40) && !isHex(indexed.commit, 64) : !isHex(indexed.archiveSha256, 64)))
                return bad(QStringLiteral("pin of the version %1").arg(v.key().left(32)));
            for (const QJsonValue& permission : pin.value(QLatin1String("permissions")).toArray()) {
                if (!profile.permissionNames.contains(permission.toString()))
                    return bad(QStringLiteral("permission of the version %1").arg(v.key().left(32)));
                indexed.permissions << permission.toString();
            }
            indexed.permissions.sort();
            indexed.permissions.removeDuplicates();
            entry.versions.insert(*version, std::move(indexed));
        }
        const QString entryId = entry.id;
        out.idBySource.insert(key, entryId);
        out.packages.insert(entryId, std::move(entry));
    }
    result = std::move(out);
    return {};
}

QString PackageIndex::load(const AppProfile& profile, const IndexSource& index, PackageIndex& out, bool& offline)
{
    out = {};
    offline = false;
    if (index.url.isEmpty())
        return QStringLiteral("the package index %1 has no URL").arg(index.name);
    const auto failed = [&](const QString& why) {
        return QStringLiteral("cannot read the package index %1 at %2: %3").arg(index.name, index.url, why);
    };
    QByteArray json;
    const bool local = index.url.startsWith(QLatin1String("file:"));
    bool unreachable = false;
    const QString why = ArchiveFetcher(profile).download(index.url, json, &unreachable);
    if (why.isEmpty()) {
        // A fresh index that this version cannot read is an error, and the
        // copy stays as it is.
        if (const QString refused = parse(json, profile, out, local); !refused.isEmpty())
            return failed(refused);
        if (!index.cache.isEmpty()) {
            // The copy records its URL: after a change of the URL, an old copy
            // does not stand in for the index.
            const QByteArray wrapped =
                QJsonDocument(QJsonObject{{QStringLiteral("url"), index.url},
                                          {QStringLiteral("index"), QJsonDocument::fromJson(json).object()}})
                    .toJson(QJsonDocument::Compact);
            QDir().mkpath(QFileInfo(index.cache).absolutePath());
            QSaveFile copy(index.cache);
            if (!copy.open(QIODevice::WriteOnly) || copy.write(wrapped) != wrapped.size() || !copy.commit())
                qWarning("cannot write the copy of the package index %s to %s: %s", qPrintable(index.name),
                         qPrintable(index.cache), qPrintable(copy.errorString()));
        }
        return {};
    }
    // Only an index that cannot be reached falls back to the copy of the
    // last good read.
    QFile copy(index.cache);
    if (!unreachable || index.cache.isEmpty() || !copy.open(QIODevice::ReadOnly))
        return failed(why);
    const QJsonObject wrapper = QJsonDocument::fromJson(copy.read(profile.limits.maxDownloadBytes + 65536)).object();
    // A copy of another URL is no copy of this index.
    if (wrapper.value(QLatin1String("url")).toString() != index.url)
        return failed(why);
    if (const QString cached =
            parse(QJsonDocument(wrapper.value(QLatin1String("index")).toObject()).toJson(QJsonDocument::Compact),
                  profile, out, local);
        !cached.isEmpty())
        return failed(QStringLiteral("%1. Its copy is not valid: %2").arg(why, cached));
    offline = true;
    return {};
}

QList<IndexEntry> PackageIndex::search(const QString& query) const
{
    // Keep up to 8 query words on the stack and spill to heap storage past 8.
    QVarLengthArray<QStringView, 8> words;
    const QStringView qv(query);
    qsizetype pos = 0;
    while (pos < qv.size()) {
        while (pos < qv.size() && qv.at(pos).isSpace())
            ++pos;
        const qsizetype start = pos;
        while (pos < qv.size() && !qv.at(pos).isSpace())
            ++pos;
        if (pos > start)
            words.append(qv.sliced(start, pos - start));
    }
    QList<IndexEntry> out;
    for (const IndexEntry& entry : packages) {
        const bool match = std::all_of(words.cbegin(), words.cend(), [&](QStringView word) {
            return entry.id.contains(word, Qt::CaseInsensitive) || entry.name.contains(word, Qt::CaseInsensitive)
                || entry.description.contains(word, Qt::CaseInsensitive);
        });
        if (match)
            out.append(entry);
    }
    return out;
}

} // namespace PhosphorPackages
