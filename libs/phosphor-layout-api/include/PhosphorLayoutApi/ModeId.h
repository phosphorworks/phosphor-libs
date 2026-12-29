// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QLatin1String>
#include <QLatin1StringView>
#include <QString>
#include <QStringView>

namespace PhosphorLayout {

/// Canonical placement mode identifiers and validation.
///
/// Every placement mode (built-in or dynamically loaded) is identified by a
/// canonical ModeId string matching `[a-z0-9][a-z0-9-]*`.
namespace ModeId {

inline constexpr QLatin1String Snapping{"snapping"};
inline constexpr QLatin1String Autotile{"autotile"};
inline constexpr QLatin1String Scrolling{"scrolling"};

/// True when @p modeId matches `[a-z0-9][a-z0-9-]*`.
inline constexpr bool isValid(QStringView modeId) noexcept
{
    if (modeId.isEmpty()) {
        return false;
    }
    const auto isAlphaNum = [](char16_t ch) constexpr noexcept {
        return (ch >= u'a' && ch <= u'z') || (ch >= u'0' && ch <= u'9');
    };
    if (!isAlphaNum(modeId.at(0).unicode())) {
        return false;
    }
    for (qsizetype i = 1; i < modeId.size(); ++i) {
        const char16_t ch = modeId.at(i).unicode();
        if (!isAlphaNum(ch) && ch != u'-') {
            return false;
        }
    }
    return true;
}

inline bool isValid(const QString& modeId) noexcept
{
    return isValid(QStringView(modeId));
}

inline constexpr bool isValid(QLatin1StringView modeId) noexcept
{
    if (modeId.isEmpty()) {
        return false;
    }
    const auto isAlphaNum = [](char ch) constexpr noexcept {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
    };
    if (!isAlphaNum(modeId.at(0).toLatin1())) {
        return false;
    }
    for (qsizetype i = 1; i < modeId.size(); ++i) {
        const char ch = modeId.at(i).toLatin1();
        if (!isAlphaNum(ch) && ch != '-') {
            return false;
        }
    }
    return true;
}

} // namespace ModeId

/// Convenience alias for @ref ModeId::isValid.
inline constexpr bool isValidModeId(QStringView modeId) noexcept
{
    return ModeId::isValid(modeId);
}

inline bool isValidModeId(const QString& modeId) noexcept
{
    return ModeId::isValid(QStringView(modeId));
}

inline constexpr bool isValidModeId(QLatin1StringView modeId) noexcept
{
    return ModeId::isValid(modeId);
}

} // namespace PhosphorLayout
