// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QLatin1String>
#include <QString>
#include <QStringView>

#include <charconv>
#include <cstring>
#include <limits>

namespace PhosphorIdentity {

/**
 * @brief Virtual-screen ID format utilities.
 *
 * Stable cross-process format for the IDs that identify a sub-region of a
 * physical monitor when the user has subdivided it: `"<physicalId>/vs:<index>"`.
 *
 * Same role as @ref WindowId for window identity — a single source of truth
 * for the wire-format string. Daemon, KWin effect, KCM, and any future
 * compositor plugin must spell it the same way; this header is the place to
 * change that spelling if it ever needs to change.
 *
 * Header-only and `inline` throughout: no link cost, safe to include
 * everywhere identity strings are handled.
 */
namespace VirtualScreenId {

/// Separator between physical screen ID and virtual index.
inline constexpr QLatin1String Separator{"/vs:"};

namespace detail {

inline qsizetype findSeparator(QStringView s)
{
    constexpr qsizetype sepLen = Separator.size();
    static_assert(sepLen > 0, "VirtualScreenId::Separator must not be empty");
    const qsizetype len = s.size();
    if (len < sepLen) {
        return -1;
    }
    const QChar* const data = s.constData();
    const char* const sepData = Separator.data();
    const auto first = static_cast<char16_t>(static_cast<unsigned char>(sepData[0]));
    const qsizetype limit = len - sepLen;
    for (qsizetype i = 0; i <= limit; ++i) {
        if (data[i].unicode() != first) {
            continue;
        }
        bool match = true;
        for (qsizetype j = 1; j < sepLen; ++j) {
            if (data[i + j].unicode() != static_cast<char16_t>(static_cast<unsigned char>(sepData[j]))) {
                match = false;
                break;
            }
        }
        if (match) {
            return i;
        }
    }
    return -1;
}

} // namespace detail

/// Check if a screen ID is a virtual screen ID (contains "/vs:").
inline bool isVirtual(const QString& screenId)
{
    return detail::findSeparator(screenId) > 0;
}

/// Extract a zero-allocation view of the physical screen ID.
/// Returns the full view if @p screenId is not a virtual screen ID.
inline QStringView extractPhysicalIdView(QStringView screenId)
{
    const qsizetype sep = detail::findSeparator(screenId);
    return (sep > 0) ? screenId.left(sep) : screenId;
}

/// Extract the physical screen ID from a virtual screen ID.
/// Returns the original ID if not a virtual screen ID.
inline QString extractPhysicalId(const QString& screenId)
{
    const qsizetype sep = detail::findSeparator(screenId);
    return (sep > 0) ? screenId.left(sep) : screenId;
}

/// Extract the virtual screen index from a virtual screen ID.
/// Returns -1 if not a virtual screen ID.
inline int extractIndex(const QString& screenId)
{
    const qsizetype sep = detail::findSeparator(screenId);
    if (sep <= 0) {
        return -1;
    }
    const QStringView suffix = QStringView(screenId).mid(sep + Separator.size());
    if (suffix.isEmpty()) {
        return -1;
    }
    // Fast path for plain ASCII digits, falling back to Qt's parser for
    // whitespace or leading '+' so behavior matches QString::toInt() exactly.
    int value = 0;
    bool allDigits = true;
    for (const QChar c : suffix) {
        const char16_t u = c.unicode();
        if (u < u'0' || u > u'9') {
            allDigits = false;
            break;
        }
        const int digit = static_cast<int>(u - u'0');
        if (value > (std::numeric_limits<int>::max() - digit) / 10) {
            return -1;
        }
        value = value * 10 + digit;
    }
    if (allDigits) {
        return value;
    }
    bool ok = false;
    const int index = suffix.toInt(&ok);
    return (ok && index >= 0) ? index : -1;
}

/// Construct a virtual screen ID from physical ID and index.
/// @pre index must be >= 0; negative indices return an empty string.
inline QString make(const QString& physicalScreenId, int index)
{
    if (physicalScreenId.isEmpty() || index < 0) {
        return {};
    }
    char numBuf[16];
    const auto [end, ec] = std::to_chars(numBuf, numBuf + sizeof(numBuf), index);
    if (ec != std::errc{}) {
        return {};
    }
    const qsizetype physLen = physicalScreenId.size();
    const qsizetype sepLen = Separator.size();
    const qsizetype digitLen = static_cast<qsizetype>(end - numBuf);
    QString out;
    out.resizeForOverwrite(physLen + sepLen + digitLen);
    QChar* dst = out.data();
    std::memcpy(dst, physicalScreenId.constData(), static_cast<std::size_t>(physLen) * sizeof(QChar));
    dst += physLen;
    for (qsizetype i = 0; i < sepLen; ++i) {
        dst[i] = QChar::fromLatin1(Separator.data()[i]);
    }
    dst += sepLen;
    for (qsizetype i = 0; i < digitLen; ++i) {
        dst[i] = QChar::fromLatin1(numBuf[i]);
    }
    return out;
}

/// Check if two screen IDs share the same physical screen.
/// For virtual screens (containing "/vs:"), strips the suffix before comparing.
inline bool samePhysical(const QString& idA, const QString& idB)
{
    return extractPhysicalIdView(idA) == extractPhysicalIdView(idB);
}

/// Detect a virtual-screen crossing: the screen IDs differ, but both belong
/// to the same physical monitor. Returns false when both IDs are plain
/// physical IDs (outputChanged handles those) or when they belong to
/// different physical monitors.
inline bool isVirtualScreenCrossing(const QString& oldScreenId, const QString& newScreenId)
{
    if (oldScreenId.isEmpty() || newScreenId.isEmpty() || oldScreenId == newScreenId) {
        return false;
    }
    const qsizetype sepA = detail::findSeparator(oldScreenId);
    const qsizetype sepB = detail::findSeparator(newScreenId);
    if (sepA <= 0 && sepB <= 0) {
        return false;
    }
    const QStringView physA = (sepA > 0) ? QStringView(oldScreenId).left(sepA) : QStringView(oldScreenId);
    const QStringView physB = (sepB > 0) ? QStringView(newScreenId).left(sepB) : QStringView(newScreenId);
    return physA == physB;
}

/// @p screenId carried onto the physical output @p physicalScreenId: a virtual
/// screen keeps its index, a bare id becomes the bare output. Whether that
/// virtual screen exists on the output is the caller's to check.
inline QString onOutput(const QString& screenId, const QString& physicalScreenId)
{
    const int index = extractIndex(screenId);
    return index >= 0 ? make(physicalScreenId, index) : physicalScreenId;
}

} // namespace VirtualScreenId

} // namespace PhosphorIdentity
