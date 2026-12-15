// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QRect>
#include <QStringView>

namespace PhosphorScreens::Detail {

/// Outcome of scanning a single `PANEL:` record from plasmashell's script output.
enum class PanelLineStatus {
    NoMatch, ///< Token did not match the expected syntax at end of line.
    Ok, ///< Valid record (with or without optional geometry).
    InvalidIndex, ///< Digit sequence matched, but screen index overflowed int.
    InvalidOffset, ///< Digit sequence matched, but offset overflowed int.
    InvalidGeometry, ///< Digit sequence matched, but a geometry component overflowed int.
};

/// Zero-allocation parsed view of one `PANEL:<idx>:<loc>:<offset>[:<x>,<y>,<w>,<h>]` record.
struct ParsedPanelLine
{
    PanelLineStatus status = PanelLineStatus::NoMatch;
    QStringView raw;
    int screenIndex = -1;
    QStringView location;
    int offset = 0;
    bool hasGeometry = false;
    QRect geometry;
};

namespace PanelParserDetail {

inline bool isAsciiDigit(QChar c) noexcept
{
    const char16_t u = c.unicode();
    return u >= u'0' && u <= u'9';
}

inline bool isAsciiWord(QChar c) noexcept
{
    const char16_t u = c.unicode();
    return (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z') || (u >= u'0' && u <= u'9') || u == u'_';
}

/// Scan an unsigned decimal digit run [0-9]+. Returns false if no digits start at @p pos.
inline bool scanUnsignedDigits(QStringView s, qsizetype& pos, QStringView& outDigits) noexcept
{
    const qsizetype start = pos;
    const qsizetype len = s.size();
    while (pos < len && isAsciiDigit(s[pos])) {
        ++pos;
    }
    if (pos == start) {
        return false;
    }
    outDigits = s.sliced(start, pos - start);
    return true;
}

/// Scan a signed decimal digit run -?[0-9]+. Returns false if syntax does not match.
inline bool scanSignedDigits(QStringView s, qsizetype& pos, QStringView& outDigits) noexcept
{
    const qsizetype start = pos;
    const qsizetype len = s.size();
    if (pos < len && s[pos] == QLatin1Char('-')) {
        ++pos;
    }
    const qsizetype digitStart = pos;
    while (pos < len && isAsciiDigit(s[pos])) {
        ++pos;
    }
    if (pos == digitStart) {
        pos = start;
        return false;
    }
    outDigits = s.sliced(start, pos - start);
    return true;
}

} // namespace PanelParserDetail

/// Parse one newline-delimited line of plasmashell panel output without allocating.
/// Matches `PANEL:<digits>:<word>:<digits>[:<signed>,<signed>,<digits>,<digits>]`
/// anchored at the end of @p line.
inline ParsedPanelLine parsePanelLine(QStringView line) noexcept
{
    constexpr QLatin1StringView kPrefix("PANEL:");
    qsizetype searchFrom = 0;
    while (true) {
        const qsizetype start = line.indexOf(kPrefix, searchFrom);
        if (start < 0) {
            return {};
        }
        qsizetype pos = start + kPrefix.size();
        const qsizetype len = line.size();

        QStringView idxToken;
        if (!PanelParserDetail::scanUnsignedDigits(line, pos, idxToken) || pos >= len
            || line[pos] != QLatin1Char(':')) {
            searchFrom = start + 1;
            continue;
        }
        ++pos;

        const qsizetype locStart = pos;
        while (pos < len && PanelParserDetail::isAsciiWord(line[pos])) {
            ++pos;
        }
        if (pos == locStart || pos >= len || line[pos] != QLatin1Char(':')) {
            searchFrom = start + 1;
            continue;
        }
        const QStringView locToken = line.sliced(locStart, pos - locStart);
        ++pos;

        QStringView offsetToken;
        if (!PanelParserDetail::scanUnsignedDigits(line, pos, offsetToken)) {
            searchFrom = start + 1;
            continue;
        }

        bool hasGeom = false;
        QStringView xTok;
        QStringView yTok;
        QStringView wTok;
        QStringView hTok;
        if (pos < len) {
            if (line[pos] != QLatin1Char(':')) {
                searchFrom = start + 1;
                continue;
            }
            ++pos;
            if (!PanelParserDetail::scanSignedDigits(line, pos, xTok) || pos >= len || line[pos] != QLatin1Char(',')) {
                searchFrom = start + 1;
                continue;
            }
            ++pos;
            if (!PanelParserDetail::scanSignedDigits(line, pos, yTok) || pos >= len || line[pos] != QLatin1Char(',')) {
                searchFrom = start + 1;
                continue;
            }
            ++pos;
            if (!PanelParserDetail::scanUnsignedDigits(line, pos, wTok) || pos >= len
                || line[pos] != QLatin1Char(',')) {
                searchFrom = start + 1;
                continue;
            }
            ++pos;
            if (!PanelParserDetail::scanUnsignedDigits(line, pos, hTok) || pos != len) {
                searchFrom = start + 1;
                continue;
            }
            hasGeom = true;
        }

        ParsedPanelLine result;
        result.raw = line.sliced(start);

        bool ok = false;
        result.screenIndex = idxToken.toInt(&ok);
        if (!ok) {
            result.status = PanelLineStatus::InvalidIndex;
            return result;
        }
        result.location = locToken;
        result.offset = offsetToken.toInt(&ok);
        if (!ok) {
            result.status = PanelLineStatus::InvalidOffset;
            return result;
        }

        if (hasGeom) {
            bool gx = false;
            bool gy = false;
            bool gw = false;
            bool gh = false;
            const int x = xTok.toInt(&gx);
            const int y = yTok.toInt(&gy);
            const int w = wTok.toInt(&gw);
            const int h = hTok.toInt(&gh);
            if (!(gx && gy && gw && gh)) {
                result.status = PanelLineStatus::InvalidGeometry;
                return result;
            }
            result.hasGeometry = true;
            result.geometry = QRect(x, y, w, h);
        }

        result.status = PanelLineStatus::Ok;
        return result;
    }
}

/// Iterate every line in @p output and invoke @p callback(const ParsedPanelLine&)
/// for each line that syntactically matches `PANEL:...`. Returns the total number
/// of syntactically matched records (including ones with out-of-range integers).
template<typename Callback>
inline int forEachPanelLine(QStringView output, Callback&& callback)
{
    int matchedCount = 0;
    qsizetype pos = 0;
    const qsizetype len = output.size();
    while (pos <= len) {
        const qsizetype nl = output.indexOf(QLatin1Char('\n'), pos);
        const qsizetype end = (nl < 0) ? len : nl;
        const QStringView line = output.sliced(pos, end - pos);
        if (line.size() >= 6) {
            const ParsedPanelLine parsed = parsePanelLine(line);
            if (parsed.status != PanelLineStatus::NoMatch) {
                ++matchedCount;
                callback(parsed);
            }
        }
        if (nl < 0) {
            break;
        }
        pos = nl + 1;
    }
    return matchedCount;
}

} // namespace PhosphorScreens::Detail
