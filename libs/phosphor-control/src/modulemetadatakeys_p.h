// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// The keys of a control module's metadata, and which of them are localizable.
//
// ModuleMetadata::parse() reads this table to tell a known key from an
// unknown one, and the phosphor-control-metadata tool reads it to find the
// strings it hands to lupdate and localizes from the module's catalogs. One
// table, so a key the parser learns is a key the tool translates. Private:
// the tool is built from this source tree and nothing else includes it.

#include <QJsonArray>
#include <QJsonValue>
#include <QLatin1String>
#include <QString>
#include <QStringView>
#include <QUrl>
#include <QtTypes>

#include <algorithm>
#include <span>

namespace PhosphorControl::ModuleMetadataKeys {

/// The `<locale>` of a `Key[<locale>]` variant that parse() can pick:
/// letters and digits in '_'-joined parts, the form of the locale variants
/// it tries (`pt_BR`, `zh_Hant_TW`, `de`). The tool writes no other.
inline constexpr QLatin1String LocalePattern("[A-Za-z0-9]+(_[A-Za-z0-9]+)*");

/// True when @p locale matches LocalePattern without regex allocation.
inline bool isValidLocaleSuffix(QStringView locale)
{
    if (locale.isEmpty()) {
        return false;
    }
    bool atPartStart = true;
    for (const QChar c : locale) {
        const char16_t u = c.unicode();
        const bool isAlnum = (u >= u'0' && u <= u'9') || (u >= u'A' && u <= u'Z') || (u >= u'a' && u <= u'z');
        if (atPartStart) {
            if (!isAlnum) {
                return false;
            }
            atPartStart = false;
        } else if (u == u'_') {
            atPartStart = true;
        } else if (!isAlnum) {
            return false;
        }
    }
    return !atPartStart;
}

/// What a key holds, as far as localization goes.
enum class Localizable : quint8 {
    No,
    /// A string, with `Key[<locale>]` variants.
    String,
    /// A list of strings, with `Key[<locale>]` variants.
    List,
};

/// Whether @p value can stand for a localizable key of kind @p kind: a
/// non-empty string, or a list holding at least one non-empty string. A
/// `Key[<locale>]` variant that is not is skipped by parse(), and the tool
/// does not count one as a translation written by hand.
inline bool isUsable(const QJsonValue& value, Localizable kind)
{
    if (kind == Localizable::String) {
        return value.isString() && !value.toStringView().isEmpty();
    }
    if (kind == Localizable::List && value.isArray()) {
        const QJsonArray items = value.toArray();
        return std::any_of(items.begin(), items.end(), [](const QJsonValue& item) {
            return item.isString() && !item.toStringView().isEmpty();
        });
    }
    return false;
}

struct Key
{
    QLatin1String name;
    Localizable localizable = Localizable::No;
};

/// The keys of the metadata's top-level object, the module itself.
inline constexpr Key Module[] = {
    {QLatin1String("Id")},
    {QLatin1String("ApiVersion")},
    {QLatin1String("Name"), Localizable::String},
    {QLatin1String("Description"), Localizable::String},
    {QLatin1String("Icon")},
    {QLatin1String("Category")},
    {QLatin1String("Parent")},
    {QLatin1String("Order")},
    {QLatin1String("Keywords"), Localizable::List},
    {QLatin1String("TranslationDomain")},
    {QLatin1String("Version")},
    {QLatin1String("AppDirectory")},
    {QLatin1String("ReleaseNotes")},
    {QLatin1String("IssuesUrl")},
    {QLatin1String("AppName")},
    {QLatin1String("License")},
    {QLatin1String("SourceUrl")},
    {QLatin1String("DocumentationUrl")},
    {QLatin1String("Categories")},
    {QLatin1String("Pages")},
    {QLatin1String("ExtensionPoints")},
    {QLatin1String("Extensions")},
    {QLatin1String("Search")},
    {QLatin1String("SearchProviders")},
    {QLatin1String("Prepare")},
    {QLatin1String("PrepareOrder")},
    {QLatin1String("PageAliases")},
};

inline constexpr Key Category[] = {
    {QLatin1String("Id")},
    {QLatin1String("Name"), Localizable::String},
    {QLatin1String("Icon")},
    {QLatin1String("Order")},
};

inline constexpr Key Page[] = {
    {QLatin1String("Id")},          {QLatin1String("Name"), Localizable::String},
    {QLatin1String("Icon")},        {QLatin1String("Parent")},
    {QLatin1String("Category")},    {QLatin1String("Keywords"), Localizable::List},
    {QLatin1String("Visibility")},  {QLatin1String("DividerAfter")},
    {QLatin1String("Counterpart")}, {QLatin1String("Anchors")},
    {QLatin1String("Group")},       {QLatin1String("Collapsible")},
    {QLatin1String("Order")},
};

inline constexpr Key ExtensionPoint[] = {
    {QLatin1String("Page")},
    {QLatin1String("Id")},
    {QLatin1String("Version")},
};

inline constexpr Key Extension[] = {
    {QLatin1String("Id")},
    {QLatin1String("Target")},
    {QLatin1String("Slot")},
    {QLatin1String("TargetVersion")},
    {QLatin1String("Name"), Localizable::String},
    {QLatin1String("Icon")},
    {QLatin1String("Keywords"), Localizable::List},
    {QLatin1String("Order")},
    {QLatin1String("Anchors")},
};

inline constexpr Key SearchEntry[] = {
    {QLatin1String("Page")},
    {QLatin1String("Extension")},
    {QLatin1String("Anchor")},
    {QLatin1String("Kind")},
    {QLatin1String("Title"), Localizable::String},
    {QLatin1String("Keywords"), Localizable::List},
    {QLatin1String("AdvancedOnly")},
};

/// A top-level key holding a list of objects, with the keys of those objects
/// and the word the tool's translator comments call one of them.
struct ObjectList
{
    QLatin1String key;
    QLatin1String label;
    std::span<const Key> keys;
};

inline constexpr ObjectList ObjectLists[] = {
    {QLatin1String("Categories"), QLatin1String("category"), Category},
    {QLatin1String("Pages"), QLatin1String("page"), Page},
    {QLatin1String("ExtensionPoints"), QLatin1String("extension point"), ExtensionPoint},
    {QLatin1String("Extensions"), QLatin1String("extension"), Extension},
    {QLatin1String("Search"), QLatin1String("search entry"), SearchEntry},
};

inline bool hasControlCharacter(QStringView s)
{
    for (const QChar ch : s) {
        if (ch.category() == QChar::Other_Control) {
            return true;
        }
    }
    return false;
}

inline bool isValidSemVerIdentifierList(QStringView s)
{
    if (s.isEmpty()) {
        return false;
    }
    qsizetype start = 0;
    while (start <= s.size()) {
        const qsizetype dot = s.indexOf(u'.', start);
        const qsizetype end = dot < 0 ? s.size() : dot;
        const QStringView ident = s.sliced(start, end - start);
        if (ident.isEmpty()) {
            return false;
        }
        for (const QChar ch : ident) {
            const char16_t u = ch.unicode();
            const bool ok =
                (u >= u'0' && u <= u'9') || (u >= u'A' && u <= u'Z') || (u >= u'a' && u <= u'z') || u == u'-';
            if (!ok) {
                return false;
            }
        }
        if (dot < 0) {
            break;
        }
        start = dot + 1;
    }
    return true;
}

/// Validates a SemVer 2.0.0 version string (dot-separated non-negative
/// integer core, optional `-prerelease` and `+build` suffixes, no whitespace).
inline bool isValidSemVer(QStringView s)
{
    if (s.isEmpty()) {
        return false;
    }
    qsizetype pos = 0;
    while (true) {
        const qsizetype segStart = pos;
        while (pos < s.size() && s.at(pos).unicode() >= u'0' && s.at(pos).unicode() <= u'9') {
            ++pos;
        }
        if (pos == segStart) {
            return false;
        }
        bool ok = false;
        const int value = s.sliced(segStart, pos - segStart).toInt(&ok);
        if (!ok || value < 0) {
            return false;
        }
        if (pos == s.size()) {
            break;
        }
        const char16_t ch = s.at(pos).unicode();
        if (ch == u'.') {
            ++pos;
            continue;
        }
        if (ch == u'-' || ch == u'+') {
            break;
        }
        return false;
    }
    if (pos < s.size() && s.at(pos) == u'-') {
        const qsizetype preStart = pos + 1;
        const qsizetype plusPos = s.indexOf(u'+', preStart);
        const QStringView preView = plusPos < 0 ? s.sliced(preStart) : s.sliced(preStart, plusPos - preStart);
        if (!isValidSemVerIdentifierList(preView)) {
            return false;
        }
        pos = plusPos < 0 ? s.size() : plusPos;
    }
    if (pos < s.size() && s.at(pos) == u'+') {
        if (!isValidSemVerIdentifierList(s.sliced(pos + 1))) {
            return false;
        }
        pos = s.size();
    }
    return pos == s.size();
}

/// Single safe path component for "AppDirectory": no leading/trailing spaces,
/// '/', '\', '..', control characters (including NUL), or leading '.'.
inline bool isValidAppDirectory(QStringView s)
{
    if (s.isEmpty() || s != s.trimmed() || s.startsWith(u'.')) {
        return false;
    }
    if (s.contains(u'/') || s.contains(u'\\') || s.contains(QLatin1String(".."))) {
        return false;
    }
    return !hasControlCharacter(s);
}

/// Safe relative path under XDG data roots for "ReleaseNotes": rejects empty
/// strings, leading/trailing whitespace, absolute paths, trailing '/', empty
/// segments, '.' or '..' segments, backslashes and control characters.
inline bool isValidRelativeDataPath(QStringView s)
{
    if (s.isEmpty() || s != s.trimmed() || s.startsWith(u'/') || s.endsWith(u'/') || s.contains(u'\\')) {
        return false;
    }
    if (hasControlCharacter(s)) {
        return false;
    }
    qsizetype start = 0;
    while (start < s.size()) {
        const qsizetype slash = s.indexOf(u'/', start);
        const qsizetype end = slash < 0 ? s.size() : slash;
        const QStringView segment = s.sliced(start, end - start);
        if (segment.isEmpty() || segment != segment.trimmed() || segment == QLatin1String(".")
            || segment == QLatin1String("..")) {
            return false;
        }
        if (slash < 0) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

/// Name of an app to show: not blank, and no control character, U+FFFE, U+FFFF
/// or half of a surrogate pair.
inline bool isValidAppName(QStringView s)
{
    return !s.trimmed().isEmpty() && !hasControlCharacter(s) && s.isValidUtf16() && !s.contains(QChar(0xFFFE))
        && !s.contains(QChar(0xFFFF));
}

/// Validated https:// URL of a web page that a host can open, with a non-empty
/// host and no userinfo, '@', backslash, or '.'/'..' path segments.
inline bool isValidWebUrl(const QString& s, QUrl* parsedOut = nullptr)
{
    if (s.isEmpty() || s != s.trimmed() || s.contains(u'\\') || hasControlCharacter(s)) {
        return false;
    }
    const QUrl url(s, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QLatin1String("https") || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.authority(QUrl::FullyEncoded).contains(QLatin1Char('@'))) {
        return false;
    }
    const auto hasUnsafePath = [](QStringView p) {
        if (p.contains(u'\\')) {
            return true;
        }
        qsizetype start = 0;
        while (start < p.size()) {
            const qsizetype slash = p.indexOf(u'/', start);
            const qsizetype end = slash < 0 ? p.size() : slash;
            const QStringView seg = p.sliced(start, end - start);
            if (seg == QLatin1String(".") || seg == QLatin1String("..")) {
                return true;
            }
            if (slash < 0) {
                break;
            }
            start = slash + 1;
        }
        return false;
    };
    if (hasUnsafePath(url.path()) || hasUnsafePath(url.path(QUrl::FullyEncoded))) {
        return false;
    }
    if (parsedOut) {
        *parsedOut = url;
    }
    return true;
}

/// Validated https:// base URL for IssuesUrl: a web URL (isValidWebUrl()) with
/// no query and no fragment, since the number of an issue goes after its path.
inline bool isValidIssuesUrl(const QString& s, QUrl* parsedOut = nullptr)
{
    QUrl url;
    if (!isValidWebUrl(s, &url) || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    if (parsedOut) {
        *parsedOut = url;
    }
    return true;
}

/// The characters of an SPDX license expression, such as
/// `GPL-3.0-or-later` or `(MIT OR Apache-2.0)`: letters, digits, `.`, `-`,
/// `+`, `:`, parentheses and single spaces between the words.
inline bool isValidLicense(QStringView s)
{
    if (s.isEmpty() || s != s.trimmed() || s.contains(QLatin1String("  "))) {
        return false;
    }
    return std::all_of(s.begin(), s.end(), [](QChar c) {
        const char16_t u = c.unicode();
        return (u >= u'0' && u <= u'9') || (u >= u'A' && u <= u'Z') || (u >= u'a' && u <= u'z') || u == u'.'
            || u == u'-' || u == u'+' || u == u':' || u == u'(' || u == u')' || u == u' ';
    });
}

/// Safe path for a runtime ReleaseNotesSource::releaseFilePath: accepts a
/// Qt resource path (`:/...` or `qrc:/...`), a clean absolute filesystem path
/// with no `..` segments or backslashes, or a valid relative XDG data path.
inline bool isValidReleaseNotesPath(QStringView s)
{
    if (s.isEmpty() || s != s.trimmed() || s.contains(u'\\') || hasControlCharacter(s)) {
        return false;
    }
    if (s.startsWith(QLatin1String("qrc:/"))) {
        s = s.sliced(4);
    } else if (s.startsWith(QLatin1String(":/"))) {
        s = s.sliced(1);
    }
    if (s.startsWith(u'/')) {
        if (s.endsWith(u'/')) {
            return false;
        }
        qsizetype start = 1;
        while (start < s.size()) {
            const qsizetype slash = s.indexOf(u'/', start);
            const qsizetype end = slash < 0 ? s.size() : slash;
            const QStringView seg = s.sliced(start, end - start);
            if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..")) {
                return false;
            }
            if (slash < 0) {
                break;
            }
            start = slash + 1;
        }
        return s.size() > 1;
    }
    return isValidRelativeDataPath(s);
}

/// Safe explicit filesystem path for ReleaseNotesSource::stateFilePath: a
/// clean absolute non-resource file path with no backslashes, `.` or `..`
/// segments, control characters, or surrounding whitespace.
inline bool isValidReleaseNotesStatePath(QStringView s)
{
    if (s.isEmpty() || s != s.trimmed() || s.contains(u'\\') || hasControlCharacter(s)) {
        return false;
    }
    if (!s.startsWith(u'/') || s.endsWith(u'/')) {
        return false;
    }
    qsizetype start = 1;
    while (start < s.size()) {
        const qsizetype slash = s.indexOf(u'/', start);
        const qsizetype end = slash < 0 ? s.size() : slash;
        const QStringView seg = s.sliced(start, end - start);
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..")) {
            return false;
        }
        if (slash < 0) {
            break;
        }
        start = slash + 1;
    }
    return s.size() > 1;
}

} // namespace PhosphorControl::ModuleMetadataKeys
