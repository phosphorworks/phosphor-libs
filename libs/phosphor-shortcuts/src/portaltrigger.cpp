// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "portaltrigger.h"

#include <QKeyCombination>
#include <QLatin1StringView>

#include <algorithm>
#include <array>
#include <utility>

namespace PhosphorShortcuts {

namespace {

using KeyName = std::pair<Qt::Key, QLatin1StringView>;

// The names of xkbcommon-keysyms.h without XKB_KEY_. A digit and a letter are
// their own names, and F1 to F35 are written from the number.
constexpr std::array kKeyNames{
    KeyName{Qt::Key_Space, "space"},
    KeyName{Qt::Key_Exclam, "exclam"},
    KeyName{Qt::Key_QuoteDbl, "quotedbl"},
    KeyName{Qt::Key_NumberSign, "numbersign"},
    KeyName{Qt::Key_Dollar, "dollar"},
    KeyName{Qt::Key_Percent, "percent"},
    KeyName{Qt::Key_Ampersand, "ampersand"},
    KeyName{Qt::Key_Apostrophe, "apostrophe"},
    KeyName{Qt::Key_ParenLeft, "parenleft"},
    KeyName{Qt::Key_ParenRight, "parenright"},
    KeyName{Qt::Key_Asterisk, "asterisk"},
    KeyName{Qt::Key_Plus, "plus"},
    KeyName{Qt::Key_Comma, "comma"},
    KeyName{Qt::Key_Minus, "minus"},
    KeyName{Qt::Key_Period, "period"},
    KeyName{Qt::Key_Slash, "slash"},
    KeyName{Qt::Key_Colon, "colon"},
    KeyName{Qt::Key_Semicolon, "semicolon"},
    KeyName{Qt::Key_Less, "less"},
    KeyName{Qt::Key_Equal, "equal"},
    KeyName{Qt::Key_Greater, "greater"},
    KeyName{Qt::Key_Question, "question"},
    KeyName{Qt::Key_At, "at"},
    KeyName{Qt::Key_BracketLeft, "bracketleft"},
    KeyName{Qt::Key_Backslash, "backslash"},
    KeyName{Qt::Key_BracketRight, "bracketright"},
    KeyName{Qt::Key_AsciiCircum, "asciicircum"},
    KeyName{Qt::Key_Underscore, "underscore"},
    KeyName{Qt::Key_QuoteLeft, "grave"},
    KeyName{Qt::Key_BraceLeft, "braceleft"},
    KeyName{Qt::Key_Bar, "bar"},
    KeyName{Qt::Key_BraceRight, "braceright"},
    KeyName{Qt::Key_AsciiTilde, "asciitilde"},
    KeyName{Qt::Key_Escape, "Escape"},
    KeyName{Qt::Key_Tab, "Tab"},
    KeyName{Qt::Key_Backtab, "Tab"}, // Qt's name of Shift+Tab
    KeyName{Qt::Key_Backspace, "BackSpace"},
    KeyName{Qt::Key_Return, "Return"},
    KeyName{Qt::Key_Enter, "KP_Enter"},
    KeyName{Qt::Key_Insert, "Insert"},
    KeyName{Qt::Key_Delete, "Delete"},
    KeyName{Qt::Key_Pause, "Pause"},
    KeyName{Qt::Key_Print, "Print"},
    KeyName{Qt::Key_SysReq, "Sys_Req"},
    KeyName{Qt::Key_Home, "Home"},
    KeyName{Qt::Key_End, "End"},
    KeyName{Qt::Key_Left, "Left"},
    KeyName{Qt::Key_Up, "Up"},
    KeyName{Qt::Key_Right, "Right"},
    KeyName{Qt::Key_Down, "Down"},
    KeyName{Qt::Key_PageUp, "Prior"},
    KeyName{Qt::Key_PageDown, "Next"},
    KeyName{Qt::Key_Menu, "Menu"},
    KeyName{Qt::Key_ScrollLock, "Scroll_Lock"},
    KeyName{Qt::Key_VolumeDown, "XF86AudioLowerVolume"},
    KeyName{Qt::Key_VolumeMute, "XF86AudioMute"},
    KeyName{Qt::Key_VolumeUp, "XF86AudioRaiseVolume"},
    KeyName{Qt::Key_MediaPlay, "XF86AudioPlay"},
    KeyName{Qt::Key_MediaPause, "XF86AudioPause"},
    KeyName{Qt::Key_MediaStop, "XF86AudioStop"},
    KeyName{Qt::Key_MediaPrevious, "XF86AudioPrev"},
    KeyName{Qt::Key_MediaNext, "XF86AudioNext"},
};

QString keyName(Qt::Key key)
{
    if ((key >= Qt::Key_0 && key <= Qt::Key_9) || (key >= Qt::Key_A && key <= Qt::Key_Z)) {
        return QString(QChar(ushort(key))).toLower();
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F35) {
        return QStringLiteral("F%1").arg(key - Qt::Key_F1 + 1);
    }
    if (const auto it = std::ranges::find(kKeyNames, key, &KeyName::first); it != kKeyNames.end()) {
        return it->second;
    }
    // Qt has a letter of another script in its upper case.
    if (key > 0xa0 && key < Qt::Key_Escape) {
        return QLatin1Char('U')
            + QString::number(uint(QChar::toLower(char32_t(key))), 16).rightJustified(4, QLatin1Char('0')).toUpper();
    }
    return {};
}

} // namespace

QString portalTrigger(const QKeySequence& sequence)
{
    if (sequence.count() != 1) {
        return {};
    }
    const QKeyCombination keys = sequence[0];
    const Qt::KeyboardModifiers modifiers = keys.keyboardModifiers();
    const QString name = keyName(keys.key());
    if (name.isEmpty() || modifiers.testFlag(Qt::KeypadModifier)) {
        return {};
    }
    // Qt has no Tab with Shift, only Backtab.
    const bool shift = modifiers.testFlag(Qt::ShiftModifier) || keys.key() == Qt::Key_Backtab;
    QString trigger;
    for (const auto& [modifier, text] : {
             std::pair{Qt::MetaModifier, QLatin1StringView("LOGO+")},
             std::pair{Qt::ControlModifier, QLatin1StringView("CTRL+")},
             std::pair{Qt::AltModifier, QLatin1StringView("ALT+")},
         }) {
        if (modifiers.testFlag(modifier)) {
            trigger += text;
        }
    }
    if (shift) {
        trigger += QLatin1StringView("SHIFT+");
    }
    return trigger + name;
}

} // namespace PhosphorShortcuts
