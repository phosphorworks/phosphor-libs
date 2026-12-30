// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import org.kde.kirigami as Kirigami

/**
 * @brief A Slider + value label in a FormLayout-compatible RowLayout.
 *
 * Wraps a Slider with an adjacent Label showing the current value
 * and an optional suffix (default "%").
 *
 * The default "%" suffix is rendered through the translatable whole-number
 * percentage format, so a locale places the sign (and any space before it)
 * where it belongs. Any other suffix is appended after the rounded value as
 * given, so a caller passes it already translated.
 *
 * For custom formatting, set formatValue to a function(value) -> string.
 * When formatValue is set, valueSuffix is ignored.
 */
RowLayout {
    id: root

    property real from: 0
    property real to: 100
    property real stepSize: 1
    //* @brief Spacing between drawn tick marks, in the slider's own units.
    //* 0 leaves the style's default (a tick per step), which is unreadable
    //* once the step is fine-grained. A negative value disables tick marks. The
    //* style hint is an int, so a slider that wants sparse ticks over a
    //* fine step has to work in whole units (percent rather than fraction).
    property int tickMarkStepSize: 0
    property real value: 0
    property string valueSuffix: "%"
    property int sliderWidth: Kirigami.Units.gridUnit * 16
    property int labelWidth: Kirigami.Units.gridUnit * 3
    property var formatValue: null
    //* @brief Screen-reader name for the INNER Slider (the focusable control).
    //* Setting Accessible.name on this RowLayout wrapper never reaches the
    //* Slider, so callers use this instead (mirrors SettingsSwitch).
    property string accessibleName: ""
    //* @brief Provides direct access to the internal Slider for Binding targets.
    readonly property alias slider: slider

    signal moved(real value)

    spacing: Kirigami.Units.smallSpacing

    Binding {
        target: slider
        property: "value"
        value: root.value
        when: !slider.pressed
        // RestoreNone: Qt 6's default (RestoreBindingOrValue) would, on
        // press, restore the value recorded before this Binding first
        // activated (the Slider's declarative default, not the user's
        // current value). The Slider's own press handling usually overwrites
        // it in the same event, which is why it has never been visible, but
        // consumers that feed a live preview from `slider.value` would show
        // the transient as a flash.
        restoreMode: Binding.RestoreNone
    }

    Slider {
        id: slider

        Accessible.name: root.accessibleName
        Kirigami.StyleHints.tickMarkStepSize: root.tickMarkStepSize
        Layout.preferredWidth: root.sliderWidth
        from: root.from
        to: root.to
        stepSize: root.stepSize
        // Emit `moved` only. Do NOT write `root.value` here. Callers bind
        // `value:` to their source and update it from `onMoved`. The new value
        // flows back through that binding and the Binding above re-syncs the
        // handle on release. Writing `root.value` imperatively would sever the
        // caller's `value:` binding, so a later EXTERNAL update to the source
        // (for example a preset that sets the value) would no longer move the
        // handle.
        onMoved: root.moved(value)
        // Turn off the style's own value readout when it exposes valueVisible.
        // SettingsSlider already shows a formatted value Label beside the track.
        Component.onCompleted: {
            // qmllint disable missing-property
            if ("valueVisible" in slider)
                slider.valueVisible = false;
            // qmllint enable missing-property
        }
    }

    Label {
        text: {
            if (root.formatValue)
                return root.formatValue(slider.value);
            const rounded = Math.round(slider.value);
            return root.valueSuffix === "%" ? qsTr("%1%", "a whole-number percentage").arg(rounded) : rounded + root.valueSuffix;
        }
        Layout.preferredWidth: root.labelWidth
        // The unit suffixes are translatable. A locale whose rendering is
        // wider than the fixed label width must elide rather than overflow.
        elide: Text.ElideRight
    }
}
