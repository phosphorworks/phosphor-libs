// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorIdentity/WindowId.h>
#include <PhosphorRules/MatchTypes.h>
#include <PhosphorRules/WindowQuery.h>

#include <QChar>
#include <QString>
#include <QStringView>

#include <optional>

namespace PhosphorRules::Detail {

static_assert(BuiltinFieldCount == 38,
              "Update readBuiltinBool, readBuiltinInt, and readBuiltinString when adding a built-in Field");

/// Direct typed read of a built-in boolean field without QVariant boxing.
inline std::optional<bool> readBuiltinBool(const WindowQuery& q, Field field) noexcept
{
    switch (field) {
    case Field::IsSticky:
        return q.isSticky;
    case Field::IsFullscreen:
        return q.isFullscreen;
    case Field::IsMinimized:
        return q.isMinimized;
    case Field::IsMaximized:
        return q.isMaximized;
    case Field::IsFocused:
        return q.isFocused;
    case Field::IsTransient:
        return q.isTransient;
    case Field::IsNotification:
        return q.isNotification;
    case Field::KeepAbove:
        return q.keepAbove;
    case Field::KeepBelow:
        return q.keepBelow;
    case Field::SkipTaskbar:
        return q.skipTaskbar;
    case Field::SkipPager:
        return q.skipPager;
    case Field::SkipSwitcher:
        return q.skipSwitcher;
    case Field::IsModal:
        return q.isModal;
    case Field::HasDecoration:
        return q.hasDecoration;
    case Field::IsResizable:
        return q.isResizable;
    case Field::IsMovable:
        return q.isMovable;
    case Field::IsMaximizable:
        return q.isMaximizable;
    default:
        return std::nullopt;
    }
}

/// Direct typed read of a built-in integer or enum field without QVariant boxing.
inline std::optional<int> readBuiltinInt(const WindowQuery& q, Field field) noexcept
{
    switch (field) {
    case Field::Pid:
        return q.pid;
    case Field::WindowType:
        return q.windowType ? std::optional<int>(static_cast<int>(*q.windowType)) : std::nullopt;
    case Field::VirtualDesktop:
        return q.virtualDesktop;
    case Field::Width:
        return q.width;
    case Field::Height:
        return q.height;
    case Field::PositionX:
        return q.positionX;
    case Field::PositionY:
        return q.positionY;
    case Field::ScreenWidth:
        return q.screenWidth;
    case Field::ScreenHeight:
        return q.screenHeight;
    default:
        return std::nullopt;
    }
}

/// Direct pointer read of a built-in string field without copying QString or boxing QVariant.
inline const QString* readBuiltinString(const WindowQuery& q, Field field) noexcept
{
    switch (field) {
    case Field::AppId:
        return q.appId ? &*q.appId : nullptr;
    case Field::WindowClass:
        return q.windowClass ? &*q.windowClass : nullptr;
    case Field::DesktopFile:
        return q.desktopFile ? &*q.desktopFile : nullptr;
    case Field::WindowRole:
        return q.windowRole ? &*q.windowRole : nullptr;
    case Field::Title:
        return q.title ? &*q.title : nullptr;
    case Field::ScreenId:
        return &q.screenId;
    case Field::Activity:
        return &q.activity;
    case Field::CaptionNormal:
        return q.captionNormal ? &*q.captionNormal : nullptr;
    case Field::ScreenOrientation:
        return &q.screenOrientation;
    case Field::ColorScheme:
        return &q.colorScheme;
    case Field::ScreenAspectRatio:
        return &q.screenAspectRatio;
    case Field::WindowTag:
        return q.windowTag ? &*q.windowTag : nullptr;
    default:
        return nullptr;
    }
}

inline char16_t asciiLower(char16_t ch) noexcept
{
    return (ch >= u'A' && ch <= u'Z') ? static_cast<char16_t>(ch | 0x20U) : ch;
}

inline bool isPureAscii(const QString& text) noexcept
{
    const QChar* data = text.constData();
    const qsizetype len = text.size();
    char16_t mask = 0;
    for (qsizetype i = 0; i < len; ++i) {
        mask |= data[i].unicode();
    }
    return mask < 128;
}

/// Case-insensitive string match against a pattern that is known to be pure ASCII
/// and pre-lowercased. Falls back to Qt's full Unicode comparison whenever the
/// subject contains any code unit >= 128.
inline bool matchAsciiLowerPattern(const QString& subject, Operator op, const QString& lowerAsciiPattern)
{
    const qsizetype sLen = subject.size();
    const qsizetype pLen = lowerAsciiPattern.size();
    const QChar* s = subject.constData();
    const QChar* p = lowerAsciiPattern.constData();

    switch (op) {
    case Operator::Equals: {
        if (sLen != pLen) {
            return false;
        }
        for (qsizetype i = 0; i < sLen; ++i) {
            const char16_t ch = s[i].unicode();
            if (ch >= 128) {
                return subject.compare(lowerAsciiPattern, Qt::CaseInsensitive) == 0;
            }
            if (asciiLower(ch) != p[i].unicode()) {
                return false;
            }
        }
        return true;
    }
    case Operator::Contains: {
        if (pLen == 0 || sLen < pLen) {
            return false;
        }
        char16_t mask = 0;
        for (qsizetype i = 0; i < sLen; ++i) {
            mask |= s[i].unicode();
        }
        if (mask >= 128) {
            return subject.contains(lowerAsciiPattern, Qt::CaseInsensitive);
        }
        const char16_t first = p[0].unicode();
        const qsizetype lastStart = sLen - pLen;
        for (qsizetype i = 0; i <= lastStart; ++i) {
            if (asciiLower(s[i].unicode()) != first) {
                continue;
            }
            qsizetype j = 1;
            while (j < pLen && asciiLower(s[i + j].unicode()) == p[j].unicode()) {
                ++j;
            }
            if (j == pLen) {
                return true;
            }
        }
        return false;
    }
    case Operator::StartsWith: {
        if (pLen == 0 || sLen < pLen) {
            return false;
        }
        for (qsizetype i = 0; i < pLen; ++i) {
            const char16_t ch = s[i].unicode();
            if (ch >= 128) {
                return subject.startsWith(lowerAsciiPattern, Qt::CaseInsensitive);
            }
            if (asciiLower(ch) != p[i].unicode()) {
                return false;
            }
        }
        return true;
    }
    case Operator::EndsWith: {
        if (pLen == 0 || sLen < pLen) {
            return false;
        }
        const qsizetype offset = sLen - pLen;
        for (qsizetype i = 0; i < pLen; ++i) {
            const char16_t ch = s[offset + i].unicode();
            if (ch >= 128) {
                return subject.endsWith(lowerAsciiPattern, Qt::CaseInsensitive);
            }
            if (asciiLower(ch) != p[i].unicode()) {
                return false;
            }
        }
        return true;
    }
    case Operator::AppIdMatches:
        return PhosphorIdentity::WindowId::appIdMatches(subject, lowerAsciiPattern);
    default:
        return false;
    }
}

/// General case-insensitive string match for arbitrary Unicode patterns.
inline bool matchStringGeneral(const QString& subject, Operator op, const QString& pattern)
{
    switch (op) {
    case Operator::Equals:
        return subject.size() == pattern.size() && subject.compare(pattern, Qt::CaseInsensitive) == 0;
    case Operator::Contains:
        return !pattern.isEmpty() && subject.size() >= pattern.size() && subject.contains(pattern, Qt::CaseInsensitive);
    case Operator::StartsWith:
        return !pattern.isEmpty() && subject.size() >= pattern.size()
            && subject.startsWith(pattern, Qt::CaseInsensitive);
    case Operator::EndsWith:
        return !pattern.isEmpty() && subject.size() >= pattern.size() && subject.endsWith(pattern, Qt::CaseInsensitive);
    case Operator::AppIdMatches:
        return PhosphorIdentity::WindowId::appIdMatches(subject, pattern);
    default:
        return false;
    }
}

} // namespace PhosphorRules::Detail
