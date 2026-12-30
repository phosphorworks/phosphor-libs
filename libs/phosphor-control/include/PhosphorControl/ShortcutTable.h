// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QVariantMap>

namespace PhosphorControl {

/// One row in the unified cross-module keyboard shortcut table.
struct PHOSPHORCONTROL_EXPORT ShortcutTableEntry
{
    /// Contributing module id. ModuleHost fills this when left empty.
    QString moduleId{};
    /// Optional source label (for example the owning service or tool name).
    QString source{};
    /// Subject heading that groups related shortcuts (for example "Windows").
    QString subject{};
    /// Stable action identifier within the provider.
    QString actionId{};
    /// Translated action label shown in the table.
    QString label{};
    /// Current key sequence in QKeySequence::PortableText form, or empty.
    QString sequence{};
    /// Factory default key sequence in QKeySequence::PortableText form, or empty.
    QString defaultSequence{};
    /// True when the user can edit or reset this row from the table.
    bool editable = true;
    /// Optional provider-specific metadata (for example command or key mode).
    QVariantMap metadata{};
    /// Display order within the provider's entries. Lower values come first.
    int order = 0;

    bool operator==(const ShortcutTableEntry&) const = default;
};

/// Says that a shortcut table provider's entries or sequences changed, so
/// ShortcutTableModel queries the provider again.
///
/// A control module hands one, with its provider, to
/// ModuleContext::registerShortcutTableProvider() or
/// ModulePrepareContext::registerShortcutTableProvider(), and emits
/// entriesChanged() whenever staged edits are discarded, applied, or reloaded.
/// The module owns the notifier, and it lives as long as the provider does.
class PHOSPHORCONTROL_EXPORT ShortcutTableProviderNotifier : public QObject
{
    Q_OBJECT

public:
    explicit ShortcutTableProviderNotifier(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

Q_SIGNALS:
    /// The provider's shortcut entries or sequences changed.
    void entriesChanged();
};

/// Dynamic source of editable keyboard shortcut rows supplied by an app or
/// control module.
///
/// Register an instance through ModuleContext::registerShortcutTableProvider(),
/// ModulePrepareContext::registerShortcutTableProvider(), or
/// ShortcutTableModel::registerProvider().
///
/// Providers that stage edits in a StagingDomain should apply changes to their
/// staged state inside setShortcutSequence() and resetShortcut(), emit
/// StagingDomain::dirtyChanged(), and emit
/// ShortcutTableProviderNotifier::entriesChanged() on discard or reload.
///
/// Like ISearchProvider, the provider must live as long as the host. A
/// provider that also inherits QObject is removed automatically when it is
/// destroyed.
class PHOSPHORCONTROL_EXPORT IShortcutTableProvider
{
public:
    virtual ~IShortcutTableProvider() = default;

    /// Return the provider's current shortcut entries (including staged edits).
    /// Runs on the GUI thread. Must not throw.
    [[nodiscard]] virtual QList<ShortcutTableEntry> shortcutTableEntries() const = 0;

    /// Stage a new key sequence for @p actionId.
    /// Returns true when the provider accepts the edit.
    virtual bool setShortcutSequence(const QString& actionId, const QString& sequence) = 0;

    /// Reset @p actionId to its default sequence.
    /// Returns true when the provider accepts the reset.
    virtual bool resetShortcut(const QString& actionId) = 0;
};

} // namespace PhosphorControl
