// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/AppProfile.h>

#include <QByteArrayView>
#include <QLatin1StringView>
#include <QStringView>

#include <array>
#include <cstring>

namespace PhosphorPackages {

namespace {
/// Suffixes of code that runs outside the app's own interpreter and shader
/// compiler: native libraries and programs, WASM, and scripts of other
/// interpreters.
inline constexpr std::array<QLatin1StringView, 36> ForeignCodeSuffixes = {
    QLatin1StringView(".so"),
    QLatin1StringView(".dll"),
    QLatin1StringView(".dylib"),
    QLatin1StringView(".exe"),
    QLatin1StringView(".wasm"),
    QLatin1StringView(".o"),
    QLatin1StringView(".a"),
    QLatin1StringView(".bin"),
    QLatin1StringView(".elf"),
    QLatin1StringView(".lua"),
    QLatin1StringView(".py"),
    QLatin1StringView(".sh"),
    QLatin1StringView(".bash"),
    QLatin1StringView(".zsh"),
    QLatin1StringView(".fish"),
    QLatin1StringView(".pl"),
    QLatin1StringView(".rb"),
    QLatin1StringView(".js"),
    QLatin1StringView(".mjs"),
    QLatin1StringView(".cjs"),
    QLatin1StringView(".ts"),
    QLatin1StringView(".php"),
    QLatin1StringView(".jar"),
    QLatin1StringView(".class"),
    QLatin1StringView(".spv"),
    // The code kinds of the apps themselves: a package holds only those
    // that its app names in codeSuffixes.
    QLatin1StringView(".luau"),
    QLatin1StringView(".qml"),
    QLatin1StringView(".glsl"),
    QLatin1StringView(".frag"),
    QLatin1StringView(".vert"),
    QLatin1StringView(".comp"),
    QLatin1StringView(".geom"),
    QLatin1StringView(".tesc"),
    QLatin1StringView(".tese"),
    QLatin1StringView(".hlsl"),
    QLatin1StringView(".wgsl"),
};

/// Whether @p content is a PE program: "MZ", and at the offset that its
/// header gives, "PE\0\0". A text file that starts with "MZ" is not one.
bool portableExecutable(const QByteArray& content) noexcept
{
    if (!content.startsWith("MZ") || content.size() < 0x40)
        return false;
    const auto byte = [&](qsizetype i) noexcept {
        return quint32(quint8(content.at(i)));
    };
    const quint32 offset = byte(0x3c) | byte(0x3d) << 8 | byte(0x3e) << 16 | byte(0x3f) << 24;
    return offset <= quint32(content.size() - 4) && std::memcmp(content.constData() + offset, "PE\0\0", 4) == 0;
}

bool hasBinarySignature(const QByteArray& content) noexcept
{
    static constexpr std::array<QByteArrayView, 7> Signatures = {
        QByteArrayView("\x7f"
                       "ELF",
                       4),
        QByteArrayView("\xfe\xed\xfa\xce", 4),
        QByteArrayView("\xfe\xed\xfa\xcf", 4),
        QByteArrayView("\xce\xfa\xed\xfe", 4),
        QByteArrayView("\xcf\xfa\xed\xfe", 4),
        QByteArrayView("\xca\xfe\xba\xbe", 4),
        QByteArrayView("\0asm", 4),
    };
    if (content.size() >= 4) {
        const QByteArrayView view(content);
        for (const QByteArrayView signature : Signatures) {
            if (view.startsWith(signature))
                return true;
        }
    }
    return portableExecutable(content);
}
} // namespace

QString AppProfile::checkFile(const QString& relativePath, const QByteArray& content, bool executable) const
{
    if (executable)
        return QStringLiteral("%1 is executable, and a package holds no programs").arg(relativePath);
    // The signatures of ELF, Mach-O (both orders, and the universal form), PE
    // and WASM binaries.
    if (hasBinarySignature(content))
        return QStringLiteral("%1 is a native or WASM binary, and a package holds no compiled code").arg(relativePath);
    if (content.startsWith("#!"))
        return QStringLiteral("%1 is a script with #!, and a package holds no programs").arg(relativePath);
    const qsizetype dot = relativePath.lastIndexOf(QLatin1Char('.'));
    if (dot >= 0) {
        const QStringView ext = QStringView(relativePath).sliced(dot);
        for (const QLatin1StringView suffix : ForeignCodeSuffixes) {
            if (ext.size() == suffix.size() && ext.compare(suffix, Qt::CaseInsensitive) == 0) {
                if (!codeSuffixes.contains(suffix))
                    return QStringLiteral("%1 is code of a kind that a package cannot hold. Its code is %2 files only")
                        .arg(relativePath, codeSuffixes.join(QStringLiteral(", ")));
                break;
            }
        }
    }
    return {};
}

bool isPackageId(const QString& id)
{
    const qsizetype size = id.size();
    if (size < 1 || size > 64)
        return false;
    const QChar* data = id.constData();
    const char16_t first = data[0].unicode();
    const bool firstOk = (first >= u'A' && first <= u'Z') || (first >= u'a' && first <= u'z')
        || (first >= u'0' && first <= u'9') || first == u'_';
    if (!firstOk)
        return false;
    for (qsizetype i = 1; i < size; ++i) {
        const char16_t ch = data[i].unicode();
        const bool ok = (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z') || (ch >= u'0' && ch <= u'9')
            || ch == u'_' || ch == u'-';
        if (!ok)
            return false;
    }
    return true;
}

bool isIndexName(const QString& name)
{
    const qsizetype size = name.size();
    if (size < 1 || size > 32)
        return false;
    const QChar* data = name.constData();
    const char16_t first = data[0].unicode();
    const bool firstOk = (first >= u'a' && first <= u'z') || (first >= u'0' && first <= u'9');
    if (!firstOk)
        return false;
    for (qsizetype i = 1; i < size; ++i) {
        const char16_t ch = data[i].unicode();
        const bool ok = (ch >= u'a' && ch <= u'z') || (ch >= u'0' && ch <= u'9') || ch == u'-';
        if (!ok)
            return false;
    }
    return true;
}

} // namespace PhosphorPackages
