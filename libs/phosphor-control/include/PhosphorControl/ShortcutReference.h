// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QList>
#include <QString>

namespace PhosphorControl {

/// One entry shown in the host's keyboard shortcut reference overlay.
struct PHOSPHORCONTROL_EXPORT ShortcutReferenceEntry
{
    /// Optional section heading that groups related shortcuts. When empty,
    /// ModuleHost fills it with the contributing module's display name.
    QString section;
    /// Human-readable key sequence (for example "Meta+Alt+P"), or empty when
    /// the shortcut is unassigned.
    QString key;
    /// Translated description of the action that the shortcut triggers.
    QString action;
    /// Display order within the module's entries. Lower values come first.
    /// Equal values keep declaration order.
    int order = 0;

    bool operator==(const ShortcutReferenceEntry&) const = default;
};

/// Dynamic source of keyboard shortcut reference entries that a control module
/// supplies.
///
/// Register an instance through ModuleContext::registerShortcutReferenceProvider
/// or ModulePrepareContext::registerShortcutReferenceProvider. ModuleHost asks
/// it for its entries when the host calls
/// ModuleHost::refreshShortcutReferences().
///
/// Like ISearchProvider, the provider must live as long as the ModuleHost
/// (parent it to the module's root object). A provider that also inherits
/// QObject is skipped automatically once it is destroyed.
class PHOSPHORCONTROL_EXPORT IShortcutReferenceProvider
{
public:
    virtual ~IShortcutReferenceProvider() = default;

    /// Return the module's current shortcut reference entries.
    /// Runs on the GUI thread. Must not throw.
    [[nodiscard]] virtual QList<ShortcutReferenceEntry> shortcutReferences() const = 0;
};

} // namespace PhosphorControl
