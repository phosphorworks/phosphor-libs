// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/Version.h>

#include <QLatin1StringView>
#include <QStringView>

#include <algorithm>
#include <charconv>

namespace PhosphorPackages {

namespace {
constexpr int MaxPart = 999999;

/// Parses one version number part: "0" or [1-9][0-9]{0,5}. Advances @p pos.
bool parsePart(QStringView text, qsizetype& pos, int& out) noexcept
{
    const qsizetype size = text.size();
    if (pos >= size)
        return false;
    const char16_t first = text.at(pos).unicode();
    if (first == u'0') {
        ++pos;
        out = 0;
        return true;
    }
    if (first < u'1' || first > u'9')
        return false;
    int value = first - u'0';
    ++pos;
    int digits = 1;
    while (pos < size && digits < 6) {
        const char16_t c = text.at(pos).unicode();
        if (c < u'0' || c > u'9')
            break;
        value = value * 10 + (c - u'0');
        ++pos;
        ++digits;
    }
    out = value;
    return true;
}

/// A version with 1 to 3 parts, and how many it had.
std::optional<std::pair<Version, int>> partial(QStringView text) noexcept
{
    qsizetype pos = 0;
    Version v;
    if (!parsePart(text, pos, v.major))
        return std::nullopt;
    int parts = 1;
    if (pos < text.size()) {
        if (text.at(pos) != QLatin1Char('.'))
            return std::nullopt;
        ++pos;
        if (!parsePart(text, pos, v.minor))
            return std::nullopt;
        ++parts;
    }
    if (pos < text.size()) {
        if (text.at(pos) != QLatin1Char('.'))
            return std::nullopt;
        ++pos;
        if (!parsePart(text, pos, v.patch))
            return std::nullopt;
        ++parts;
    }
    if (pos != text.size())
        return std::nullopt;
    return std::pair{v, parts};
}

/// Formats major.minor.patch (with optional leading 'v') on the stack.
QString formatVersion(const Version& v, bool withV)
{
    char buf[48];
    char* cur = buf;
    if (withV)
        *cur++ = 'v';
    const auto appendInt = [&](int value) {
        const auto [ptr, ec] = std::to_chars(cur, cur + 12, value);
        Q_ASSERT(ec == std::errc{});
        cur = ptr;
    };
    appendInt(v.major);
    *cur++ = '.';
    appendInt(v.minor);
    *cur++ = '.';
    appendInt(v.patch);
    return QString::fromLatin1(buf, static_cast<qsizetype>(cur - buf));
}

/// The first version above every version that starts with the @p parts
/// first parts of @p v. Nothing when that is past the largest version.
std::optional<Version> next(const Version& v, int parts)
{
    Version n;
    if (parts == 1) {
        if (v.major >= MaxPart)
            return std::nullopt;
        n.major = v.major + 1;
    } else if (parts == 2) {
        if (v.minor >= MaxPart)
            return next(v, 1);
        n = {v.major, v.minor + 1, 0};
    } else {
        if (v.patch >= MaxPart)
            return next(v, 2);
        n = {v.major, v.minor, v.patch + 1};
    }
    return n;
}
} // namespace

std::optional<Version> Version::parse(const QString& text)
{
    const auto p = partial(QStringView(text));
    if (!p || p->second != 3)
        return std::nullopt;
    return p->first;
}

std::optional<Version> Version::fromTag(const QString& tag)
{
    if (!tag.startsWith(QLatin1Char('v')))
        return std::nullopt;
    const auto p = partial(QStringView(tag).sliced(1));
    if (!p || p->second != 3)
        return std::nullopt;
    return p->first;
}

QString Version::toString() const
{
    return formatVersion(*this, false);
}

QString Version::tag() const
{
    return formatVersion(*this, true);
}

VersionRange::VersionRange()
    : m_text(QStringLiteral("*"))
{
}

VersionRange VersionRange::exactly(const Version& version)
{
    VersionRange range;
    range.m_lower = Bound{version, true};
    range.m_upper = Bound{version, true};
    range.m_text = version.toString();
    return range;
}

std::optional<VersionRange> VersionRange::parse(const QString& text, QString* error)
{
    const auto fail = [&](const QString& why) -> std::optional<VersionRange> {
        if (error)
            *error = QStringLiteral("the version range \"%1\" %2").arg(text.left(64), why);
        return std::nullopt;
    };
    const QString trimmed = text.simplified();
    if (trimmed.isEmpty() || trimmed.size() > 128)
        return fail(QStringLiteral("must have 1 to 128 characters"));
    VersionRange range;
    range.m_text = trimmed;
    const auto lower = [&](const Version& v, bool inclusive) {
        if (!range.m_lower || v > range.m_lower->version || (v == range.m_lower->version && !inclusive))
            range.m_lower = Bound{v, inclusive};
    };
    const auto upper = [&](const std::optional<Version>& v, bool inclusive) {
        if (!v)
            return;
        if (!range.m_upper || *v < range.m_upper->version || (*v == range.m_upper->version && !inclusive))
            range.m_upper = Bound{*v, inclusive};
    };

    // Split simplified text into up to 4 space-delimited comparators on the stack.
    QStringView comparators[4];
    int comparatorCount = 0;
    const QStringView trimmedView(trimmed);
    qsizetype pos = 0;
    while (pos < trimmedView.size()) {
        if (comparatorCount == 4)
            return fail(QStringLiteral("has more than 4 comparators"));
        const qsizetype space = trimmedView.indexOf(QLatin1Char(' '), pos);
        const qsizetype end = space < 0 ? trimmedView.size() : space;
        comparators[comparatorCount++] = trimmedView.sliced(pos, end - pos);
        pos = space < 0 ? trimmedView.size() : space + 1;
    }

    static constexpr QLatin1StringView Operators[] = {
        QLatin1StringView(">="), QLatin1StringView("<="), QLatin1StringView(">"), QLatin1StringView("<"),
        QLatin1StringView("="),  QLatin1StringView("^"),  QLatin1StringView("~"),
    };
    for (int i = 0; i < comparatorCount; ++i) {
        const QStringView comparator = comparators[i];
        if (comparator == QLatin1StringView("*")) {
            if (comparatorCount != 1)
                return fail(QStringLiteral("joins * with another comparator"));
            continue;
        }
        QLatin1StringView op;
        for (const QLatin1StringView candidate : Operators) {
            if (comparator.startsWith(candidate)) {
                op = candidate;
                break;
            }
        }
        const auto p = partial(comparator.sliced(op.size()));
        if (!p)
            return fail(QStringLiteral("has the comparator \"%1\", which is not a version with an optional "
                                       ">=, >, <=, <, =, ^ or ~")
                            .arg(comparator.left(32).toString()));
        const auto [v, parts] = *p;
        if (op == QLatin1StringView(">=")) {
            lower(v, true);
        } else if (op == QLatin1StringView(">")) {
            if (parts == 3)
                lower(v, false);
            else if (const auto n = next(v, parts))
                lower(*n, true);
            else
                return fail(QStringLiteral("contains no version"));
        } else if (op == QLatin1StringView("<")) {
            upper(v, false);
        } else if (op == QLatin1StringView("<=")) {
            if (parts == 3)
                upper(v, true);
            else
                upper(next(v, parts), false);
        } else if (op == QLatin1StringView("^")) {
            lower(v, true);
            // The first part that is not zero is the one that may not change.
            int fixed = 1;
            if (v.major == 0 && parts >= 2)
                fixed = (v.minor == 0 && parts == 3) ? 3 : 2;
            upper(next(v, fixed), false);
        } else if (op == QLatin1StringView("~")) {
            lower(v, true);
            upper(next(v, parts == 1 ? 1 : 2), false);
        } else if (parts == 3) {
            lower(v, true);
            upper(v, true);
        } else {
            lower(v, true);
            upper(next(v, parts), false);
        }
    }
    return range;
}

bool VersionRange::contains(const Version& version) const
{
    if (m_lower && (version < m_lower->version || (version == m_lower->version && !m_lower->inclusive)))
        return false;
    if (m_upper && (version > m_upper->version || (version == m_upper->version && !m_upper->inclusive)))
        return false;
    return true;
}

QString VersionRange::toString() const
{
    return m_text;
}

std::optional<Version> VersionRange::highest(const QList<Version>& versions) const
{
    std::optional<Version> best;
    for (const Version& v : versions) {
        if (contains(v) && (!best || v > *best))
            best = v;
    }
    return best;
}

} // namespace PhosphorPackages
