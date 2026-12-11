// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami

/**
 * @brief Inset separator for use between SettingsRow items inside a card.
 */
Kirigami.Separator {
    /// Advanced-mode tier, mirroring SettingsRow.advancedOnly. Give a
    /// separator the SAME advancedOnly (and enabled) condition as the row it
    /// adjoins so the pair collapses together.
    property bool advancedOnly: false
    /// Whether the settings app is in advanced mode. The host binds it from
    /// its own view state wherever it sets advancedOnly, so the component
    /// reads no context property.
    property bool advancedMode: false

    // Hide when disabled, mirroring SettingsRow's `visible: enabled`. In a
    // master-toggle card that is switched off, the rows collapse out. Without
    // this the interleaved separators would remain as stray lines floating over
    // the dimmed body. Consumers that set their own `visible` override this.
    visible: enabled && (!advancedOnly || advancedMode)

    Layout.fillWidth: true
    Layout.leftMargin: Kirigami.Units.largeSpacing
    Layout.rightMargin: Kirigami.Units.largeSpacing
}
