// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "PhosphorControl/ShortcutTable.h"
#include "phosphorcontrol_export.h"

#include <QAbstractListModel>
#include <QList>
#include <QMetaObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

namespace PhosphorControl {

/// Unified cross-module editable keyboard shortcut table model.
///
/// Aggregates ShortcutTableEntry rows from all registered
/// IShortcutTableProvider instances (across loaded control modules and
/// optional host providers), normalizes key sequences, detects cross-module
/// and intra-module sequence conflicts, and routes setSequence() and
/// resetShortcut() edits back to the owning provider.
///
/// GUI thread only.
class PHOSPHORCONTROL_EXPORT ShortcutTableModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(QVariantList conflicts READ conflicts NOTIFY conflictsChanged)
    Q_PROPERTY(int conflictCount READ conflictCount NOTIFY conflictsChanged)
    Q_PROPERTY(QString conflictSummary READ conflictSummary NOTIFY conflictsChanged)
    Q_PROPERTY(QStringList subjects READ subjects NOTIFY subjectsChanged)

public:
    enum Role {
        ModuleIdRole = Qt::UserRole + 1,
        SourceRole,
        SubjectRole,
        ActionIdRole,
        LabelRole,
        SequenceRole,
        NormalizedSequenceRole,
        DefaultSequenceRole,
        EditableRole,
        MetadataRole,
        OrderRole,
        IsModifiedRole,
        HasConflictRole,
        ConflictTargetsRole,
    };
    Q_ENUM(Role)

    explicit ShortcutTableModel(QObject* parent = nullptr);
    ~ShortcutTableModel() override;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    /// Distinct conflicts across all rows. Each map contains `sequence`,
    /// `count`, `rows`, `labels`, and `entries`.
    [[nodiscard]] QVariantList conflicts() const;
    /// Number of distinct normalized key sequences that have two or more rows.
    [[nodiscard]] int conflictCount() const;
    /// Translated summary of active conflicts, or empty when none exist.
    [[nodiscard]] QString conflictSummary() const;
    /// Distinct non-empty subjects in display order.
    [[nodiscard]] QStringList subjects() const;

    /// Canonicalize @p sequence for conflict comparison. Standard Qt key
    /// sequences use QKeySequence::PortableText; non-Qt tokens fall back to a
    /// canonical modifier order (`Meta`, `Ctrl`, `Alt`, `Shift`).
    Q_INVOKABLE static QString normalizeSequence(const QString& sequence);

    /// Return a map of all roles for @p row, or an empty map when out of range.
    Q_INVOKABLE QVariantMap entryAt(int row) const;
    /// Route a sequence edit for @p row to its owning provider and refresh.
    /// Returns false when @p row is invalid, not editable, its provider is
    /// gone, or the provider refuses the edit.
    Q_INVOKABLE bool setSequence(int row, const QString& sequence);
    /// Route a reset for @p row to its owning provider and refresh.
    /// Returns false when @p row is invalid, not editable, its provider is
    /// gone, or the provider refuses the reset.
    Q_INVOKABLE bool resetShortcut(int row);
    /// Re-query every registered provider and recompute rows and conflicts.
    Q_INVOKABLE void refresh();

    /// Register @p provider under @p moduleId (with optional @p notifier) and
    /// refresh. Returns false for a null provider, duplicate registration, or
    /// QObject living in another thread.
    bool registerProvider(const QString& moduleId, IShortcutTableProvider* provider,
                          ShortcutTableProviderNotifier* notifier = nullptr);
    /// Remove every provider registered under @p moduleId and refresh.
    void unregisterModuleProviders(const QString& moduleId);
    /// Replace every provider in deterministic display order (used by
    /// ModuleHost when modules load, prepare, fail, or withdraw) and refresh.
    struct ProviderBinding
    {
        QString moduleId;
        IShortcutTableProvider* provider = nullptr;
        QPointer<QObject> providerObject;
        bool isProviderObject = false;
        QPointer<ShortcutTableProviderNotifier> notifier;
    };
    void setModuleProviders(QList<ProviderBinding> providers);
    /// Remove all providers (both host and module) and clear the model.
    void clearProviders();

Q_SIGNALS:
    void countChanged();
    void conflictsChanged();
    void subjectsChanged();

private:
    struct ProviderRecord
    {
        QString moduleId;
        IShortcutTableProvider* provider = nullptr;
        QPointer<QObject> providerObject;
        bool isProviderObject = false;
        QPointer<ShortcutTableProviderNotifier> notifier;
        QList<QMetaObject::Connection> connections;
    };

    struct Row
    {
        ShortcutTableEntry entry;
        QString normalizedSequence;
        bool isModified = false;
        bool hasConflict = false;
        QStringList conflictTargets;
        IShortcutTableProvider* provider = nullptr;
        QPointer<QObject> providerObject;
        bool isProviderObject = false;

        bool sameContent(const Row& other) const
        {
            return entry == other.entry && normalizedSequence == other.normalizedSequence
                && isModified == other.isModified && hasConflict == other.hasConflict
                && conflictTargets == other.conflictTargets;
        }
    };

    void connectRecord(ProviderRecord& record);
    void disconnectRecord(ProviderRecord& record);
    void scheduleRefresh();

    /// Providers added directly via registerProvider().
    QList<ProviderRecord> m_directProviders;
    /// Providers synchronized from ModuleHost via setModuleProviders().
    QList<ProviderRecord> m_moduleProviders;
    QList<Row> m_rows;
    QVariantList m_conflicts;
    QString m_conflictSummary;
    QStringList m_subjects;
    bool m_refreshScheduled = false;
};

} // namespace PhosphorControl
