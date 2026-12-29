// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls

/**
 * @brief A field for a time of day, in the format of the locale.
 *
 * `minutes` is the number of minutes after midnight, 0 to 1439. The caller owns
 * it, as for SettingsTextField. The user types a time, or steps with the
 * buttons and the Up and Down keys. A step goes past midnight.
 */
SpinBox {
    id: root

    property int minutes: 0
    //* @brief Screen-reader name. The title of the row, usually.
    property string accessibleName

    signal minutesModified(int minutes)

    readonly property int _day: 24 * 60
    readonly property bool _twelveHours: /a/i.test(root.locale.timeFormat(Locale.ShortFormat))

    // The ten digits of the locale. A list, because some are outside the range
    // of one QChar.
    readonly property var _digits: {
        const zero = root.locale.zeroDigit.codePointAt(0);
        return Array.from({
            "length": 10
        }, (none, index) => String.fromCodePoint(zero + index));
    }

    function _show() {
        if (root.value !== root.minutes)
            root.value = root.minutes;
    }

    function _format(value: int): string {
        const inDay = (value + root._day) % root._day;
        // A day with no change to or from summer time.
        return new Date(2000, 0, 1, Math.floor(inDay / 60), inDay % 60).toLocaleTimeString(root.locale, Locale.ShortFormat);
    }

    // The minutes of a typed time, or -1 when it is none.
    function _parse(text: string): int {
        let plain = "";
        for (const c of text) {
            const digit = root._digits.indexOf(c);
            plain += digit >= 0 ? String(digit) : c;
        }
        const found = /(\d{1,2})\D+(\d{1,2})/.exec(plain);
        if (!found)
            return -1;
        let hour = Number(found[1]);
        const minute = Number(found[2]);
        if (root._twelveHours) {
            const afternoon = text.toLowerCase().includes(root.locale.pmText.toLowerCase());
            if (hour < 1 || hour > 12)
                return -1;
            hour = hour % 12 + (afternoon ? 12 : 0);
        }
        return hour < 24 && minute < 60 ? hour * 60 + minute : -1;
    }

    // Only a complete time is acceptable, with as many digits as the locale
    // shows. The desktop style takes the value after each character, and
    // another text would change under the cursor. Return and the loss of the
    // focus also take a shorter time, such as 7:35, through valueFromText.
    function _pattern(): string {
        const format = root.locale.timeFormat(Locale.ShortFormat);
        const digits = "0-9" + root._digits.join("");
        const escape = text => text.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
        const half = root._twelveHours ? "(?=.*(" + escape(root.locale.amText) + "|" + escape(root.locale.pmText) + "))" : "";
        const other = "[^" + digits + "]";
        const digit = "[" + digits + "]";
        const time = (hour, minute) => other + "{0,12}" + digit + hour + other + "{1,12}" + digit + minute + other + "{0,12}";
        const any = "{1,2}";
        const shown = time(/hh/i.test(format) ? "{2}" : any, /mm/.test(format) ? "{2}" : any);
        // A shorter time is only a part of the second form, because nobody
        // types a line break. So the user can type it.
        return "^" + half + "(?:" + shown + "|" + time(any, any) + "\\n)$";
    }

    // One step past each end of the day, so that a step at midnight goes on
    // in the same steps. The value goes back into the day at once.
    from: -root.stepSize
    to: root._day - 1 + root.stepSize
    stepSize: 5
    editable: true
    inputMethodHints: Qt.ImhTime
    validator: RegularExpressionValidator {
        regularExpression: new RegExp(root._pattern(), "i")
    }
    textFromValue: value => root._format(value)
    valueFromText: text => {
        const parsed = root._parse(text);
        return parsed < 0 ? root.value : parsed;
    }
    Accessible.name: root.accessibleName
    // The value is a number of minutes, so the description has the time.
    Accessible.description: root.displayText
    Component.onCompleted: root._show()
    onMinutesChanged: root._show()
    onValueModified: {
        const inDay = (root.value + root._day) % root._day;
        if (inDay !== root.minutes)
            root.minutesModified(inDay);
        // The caller can refuse the time.
        root._show();
    }
}
