// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ShortcutTableModel.h"

#include "PhosphorControl/StagingDomain.h"

#include <QHash>
#include <QKeySequence>
#include <QMetaObject>
#include <QThread>

#include <algorithm>
#include <ranges>
#include <utility>

namespace PhosphorControl {

namespace {

int modifierRank(const QString& token)
{
    const QString lower = token.toLower();
    if (lower == QLatin1String("meta") || lower == QLatin1String("super") || lower == QLatin1String("win")) {
        return 0;
    }
    if (lower == QLatin1String("ctrl") || lower == QLatin1String("control")) {
        return 1;
    }
    if (lower == QLatin1String("alt")) {
        return 2;
    }
    if (lower == QLatin1String("shift")) {
        return 3;
    }
    return -1;
}

QString canonicalModifier(int rank)
{
    switch (rank) {
    case 0:
        return QStringLiteral("Meta");
    case 1:
        return QStringLiteral("Ctrl");
    case 2:
        return QStringLiteral("Alt");
    case 3:
        return QStringLiteral("Shift");
    default:
        return QString();
    }
}

QString normalizeFallbackChord(const QString& chord)
{
    const QString trimmed = chord.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    QStringList parts;
    QString current;
    for (qsizetype i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        if (ch == QLatin1Char('+') && !current.trimmed().isEmpty()) {
            parts.append(current.trimmed());
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (!current.trimmed().isEmpty()) {
        parts.append(current.trimmed());
    }
    bool hasMod[4] = {false, false, false, false};
    QStringList keys;
    for (const QString& part : std::as_const(parts)) {
        const int rank = modifierRank(part);
        if (rank >= 0) {
            hasMod[rank] = true;
        } else {
            keys.append(part);
        }
    }
    QStringList out;
    for (int r = 0; r < 4; ++r) {
        if (hasMod[r]) {
            out.append(canonicalModifier(r));
        }
    }
    for (const QString& key : std::as_const(keys)) {
        out.append(key);
    }
    return out.join(QLatin1Char('+'));
}

QStringList splitChords(const QString& sequence)
{
    QStringList chords;
    QString current;
    for (qsizetype i = 0; i < sequence.size(); ++i) {
        const QChar ch = sequence.at(i);
        if (ch == QLatin1Char(',')) {
            const QStringView trimmedCurrent = QStringView(current).trimmed();
            if (!trimmedCurrent.isEmpty() && !trimmedCurrent.endsWith(QLatin1Char('+'))) {
                chords.append(trimmedCurrent.toString());
                current.clear();
                continue;
            }
        }
        current.append(ch);
    }
    const QString trimmedTail = current.trimmed();
    if (!trimmedTail.isEmpty()) {
        chords.append(trimmedTail);
    }
    return chords;
}

QString normalizeChord(const QString& chord)
{
    const QString canonical = normalizeFallbackChord(chord);
    if (canonical.isEmpty()) {
        return QString();
    }
    const QKeySequence parsed = QKeySequence::fromString(canonical, QKeySequence::PortableText);
    if (parsed.count() == 1 && parsed[0].key() != Qt::Key_unknown && parsed[0].key() != 0) {
        const QString portable = parsed.toString(QKeySequence::PortableText);
        if (!portable.isEmpty()) {
            return portable;
        }
    }
    return canonical;
}

} // namespace

ShortcutTableModel::ShortcutTableModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

ShortcutTableModel::~ShortcutTableModel()
{
    for (ProviderRecord& record : m_directProviders) {
        disconnectRecord(record);
    }
    for (ProviderRecord& record : m_moduleProviders) {
        disconnectRecord(record);
    }
}

int ShortcutTableModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return static_cast<int>(m_rows.size());
}

QVariant ShortcutTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) {
        return {};
    }
    const Row& row = m_rows.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case LabelRole:
        return row.entry.label;
    case ModuleIdRole:
        return row.entry.moduleId;
    case SourceRole:
        return row.entry.source;
    case SubjectRole:
        return row.entry.subject;
    case ActionIdRole:
        return row.entry.actionId;
    case SequenceRole:
        return row.entry.sequence;
    case NormalizedSequenceRole:
        return row.normalizedSequence;
    case DefaultSequenceRole:
        return row.entry.defaultSequence;
    case EditableRole:
        return row.entry.editable;
    case MetadataRole:
        return row.entry.metadata;
    case OrderRole:
        return row.entry.order;
    case IsModifiedRole:
        return row.isModified;
    case HasConflictRole:
        return row.hasConflict;
    case ConflictTargetsRole:
        return row.conflictTargets;
    default:
        return {};
    }
}

QHash<int, QByteArray> ShortcutTableModel::roleNames() const
{
    return {
        {ModuleIdRole, QByteArrayLiteral("moduleId")},
        {SourceRole, QByteArrayLiteral("source")},
        {SubjectRole, QByteArrayLiteral("subject")},
        {ActionIdRole, QByteArrayLiteral("actionId")},
        {LabelRole, QByteArrayLiteral("label")},
        {SequenceRole, QByteArrayLiteral("sequence")},
        {NormalizedSequenceRole, QByteArrayLiteral("normalizedSequence")},
        {DefaultSequenceRole, QByteArrayLiteral("defaultSequence")},
        {EditableRole, QByteArrayLiteral("editable")},
        {MetadataRole, QByteArrayLiteral("metadata")},
        {OrderRole, QByteArrayLiteral("order")},
        {IsModifiedRole, QByteArrayLiteral("isModified")},
        {HasConflictRole, QByteArrayLiteral("hasConflict")},
        {ConflictTargetsRole, QByteArrayLiteral("conflictTargets")},
    };
}

QVariantList ShortcutTableModel::conflicts() const
{
    return m_conflicts;
}

int ShortcutTableModel::conflictCount() const
{
    return static_cast<int>(m_conflicts.size());
}

QString ShortcutTableModel::conflictSummary() const
{
    return m_conflictSummary;
}

QStringList ShortcutTableModel::subjects() const
{
    return m_subjects;
}

QString ShortcutTableModel::normalizeSequence(const QString& sequence)
{
    const QString trimmed = sequence.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    const QStringList rawChords = splitChords(trimmed);
    QStringList chords;
    chords.reserve(rawChords.size());
    for (const QString& raw : rawChords) {
        const QString normalized = normalizeChord(raw);
        if (!normalized.isEmpty()) {
            chords.append(normalized);
        }
    }
    return chords.join(QStringLiteral(", "));
}

QVariantMap ShortcutTableModel::entryAt(int row) const
{
    if (row < 0 || row >= m_rows.size()) {
        return {};
    }
    const Row& r = m_rows.at(row);
    QVariantMap map;
    map.insert(QStringLiteral("moduleId"), r.entry.moduleId);
    map.insert(QStringLiteral("source"), r.entry.source);
    map.insert(QStringLiteral("subject"), r.entry.subject);
    map.insert(QStringLiteral("actionId"), r.entry.actionId);
    map.insert(QStringLiteral("label"), r.entry.label);
    map.insert(QStringLiteral("sequence"), r.entry.sequence);
    map.insert(QStringLiteral("normalizedSequence"), r.normalizedSequence);
    map.insert(QStringLiteral("defaultSequence"), r.entry.defaultSequence);
    map.insert(QStringLiteral("editable"), r.entry.editable);
    map.insert(QStringLiteral("metadata"), r.entry.metadata);
    map.insert(QStringLiteral("order"), r.entry.order);
    map.insert(QStringLiteral("isModified"), r.isModified);
    map.insert(QStringLiteral("hasConflict"), r.hasConflict);
    map.insert(QStringLiteral("conflictTargets"), r.conflictTargets);
    return map;
}

bool ShortcutTableModel::setSequence(int row, const QString& sequence)
{
    if (row < 0 || row >= m_rows.size()) {
        return false;
    }
    const Row target = m_rows.at(row);
    if (!target.entry.editable || !target.provider) {
        return false;
    }
    if (target.isProviderObject && !target.providerObject) {
        refresh();
        return false;
    }
    const bool ok = target.provider->setShortcutSequence(target.entry.actionId, sequence);
    if (ok) {
        refresh();
    }
    return ok;
}

bool ShortcutTableModel::resetShortcut(int row)
{
    if (row < 0 || row >= m_rows.size()) {
        return false;
    }
    const Row target = m_rows.at(row);
    if (!target.entry.editable || !target.provider) {
        return false;
    }
    if (target.isProviderObject && !target.providerObject) {
        refresh();
        return false;
    }
    const bool ok = target.provider->resetShortcut(target.entry.actionId);
    if (ok) {
        refresh();
    }
    return ok;
}

bool ShortcutTableModel::registerProvider(const QString& moduleId, IShortcutTableProvider* provider,
                                          ShortcutTableProviderNotifier* notifier)
{
    if (!provider) {
        return false;
    }
    const auto matchesProvider = [provider](const ProviderRecord& record) {
        return record.provider == provider;
    };
    if (std::ranges::any_of(m_directProviders, matchesProvider)
        || std::ranges::any_of(m_moduleProviders, matchesProvider)) {
        return false;
    }
    QObject* const object = dynamic_cast<QObject*>(provider);
    if (object && object->thread() != thread()) {
        return false;
    }
    if (notifier && notifier->thread() != thread()) {
        return false;
    }
    ProviderRecord record;
    record.moduleId = moduleId;
    record.provider = provider;
    record.providerObject = object;
    record.isProviderObject = object != nullptr;
    record.notifier = notifier;
    connectRecord(record);
    m_directProviders.append(std::move(record));
    refresh();
    return true;
}

void ShortcutTableModel::unregisterModuleProviders(const QString& moduleId)
{
    bool removedAny = false;
    for (qsizetype i = m_directProviders.size() - 1; i >= 0; --i) {
        if (m_directProviders.at(i).moduleId == moduleId) {
            disconnectRecord(m_directProviders[i]);
            m_directProviders.removeAt(i);
            removedAny = true;
        }
    }
    for (qsizetype i = m_moduleProviders.size() - 1; i >= 0; --i) {
        if (m_moduleProviders.at(i).moduleId == moduleId) {
            disconnectRecord(m_moduleProviders[i]);
            m_moduleProviders.removeAt(i);
            removedAny = true;
        }
    }
    if (removedAny) {
        refresh();
    }
}

void ShortcutTableModel::setModuleProviders(QList<ProviderBinding> providers)
{
    for (ProviderRecord& record : m_moduleProviders) {
        disconnectRecord(record);
    }
    m_moduleProviders.clear();
    m_moduleProviders.reserve(providers.size());
    for (ProviderBinding& binding : providers) {
        if (!binding.provider) {
            continue;
        }
        if (binding.isProviderObject && !binding.providerObject) {
            continue;
        }
        QObject* const detectedObject = dynamic_cast<QObject*>(binding.provider);
        QObject* const providerObject = binding.providerObject ? binding.providerObject.data() : detectedObject;
        const bool isProviderObject = binding.isProviderObject || providerObject != nullptr;
        if (isProviderObject && !providerObject) {
            continue;
        }
        if (providerObject && providerObject->thread() != thread()) {
            continue;
        }
        if (binding.notifier && binding.notifier->thread() != thread()) {
            continue;
        }
        const auto matchesProvider = [provider = binding.provider](const ProviderRecord& record) {
            return record.provider == provider;
        };
        if (std::ranges::any_of(m_directProviders, matchesProvider)
            || std::ranges::any_of(m_moduleProviders, matchesProvider)) {
            continue;
        }
        ProviderRecord record;
        record.moduleId = std::move(binding.moduleId);
        record.provider = binding.provider;
        record.providerObject = providerObject;
        record.isProviderObject = isProviderObject;
        record.notifier = binding.notifier;
        connectRecord(record);
        m_moduleProviders.append(std::move(record));
    }
    refresh();
}

void ShortcutTableModel::clearProviders()
{
    for (ProviderRecord& record : m_directProviders) {
        disconnectRecord(record);
    }
    for (ProviderRecord& record : m_moduleProviders) {
        disconnectRecord(record);
    }
    m_directProviders.clear();
    m_moduleProviders.clear();
    refresh();
}

void ShortcutTableModel::connectRecord(ProviderRecord& record)
{
    if (record.notifier) {
        record.connections.append(connect(record.notifier.data(), &ShortcutTableProviderNotifier::entriesChanged, this,
                                          &ShortcutTableModel::refresh));
    }
    if (record.isProviderObject && record.providerObject) {
        record.connections.append(
            connect(record.providerObject.data(), &QObject::destroyed, this, &ShortcutTableModel::scheduleRefresh));
        if (auto* const domain = qobject_cast<StagingDomain*>(record.providerObject.data())) {
            record.connections.append(
                connect(domain, &StagingDomain::applyResult, this, &ShortcutTableModel::scheduleRefresh));
            record.connections.append(
                connect(domain, &StagingDomain::discardResult, this, &ShortcutTableModel::scheduleRefresh));
        }
    }
}

void ShortcutTableModel::disconnectRecord(ProviderRecord& record)
{
    for (const QMetaObject::Connection& conn : std::as_const(record.connections)) {
        disconnect(conn);
    }
    record.connections.clear();
}

void ShortcutTableModel::scheduleRefresh()
{
    if (m_refreshScheduled) {
        return;
    }
    m_refreshScheduled = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            m_refreshScheduled = false;
            refresh();
        },
        Qt::QueuedConnection);
}

void ShortcutTableModel::refresh()
{
    // Prune dead QObject providers before snapshotting.
    const auto pruneDead = [this](QList<ProviderRecord>& list) {
        for (qsizetype i = list.size() - 1; i >= 0; --i) {
            if (list.at(i).isProviderObject && !list.at(i).providerObject) {
                disconnectRecord(list[i]);
                list.removeAt(i);
            }
        }
    };
    pruneDead(m_directProviders);
    pruneDead(m_moduleProviders);

    // Snapshot lightweight descriptors so plugin code in shortcutTableEntries()
    // cannot invalidate iteration if it re-enters.
    struct Snapshot
    {
        QString moduleId;
        IShortcutTableProvider* provider = nullptr;
        QPointer<QObject> providerObject;
        bool isProviderObject = false;
    };
    QList<Snapshot> snapshots;
    snapshots.reserve(m_directProviders.size() + m_moduleProviders.size());
    for (const ProviderRecord& record : std::as_const(m_directProviders)) {
        snapshots.append(Snapshot{record.moduleId, record.provider, record.providerObject, record.isProviderObject});
    }
    for (const ProviderRecord& record : std::as_const(m_moduleProviders)) {
        snapshots.append(Snapshot{record.moduleId, record.provider, record.providerObject, record.isProviderObject});
    }

    QList<Row> nextRows;
    for (const Snapshot& snap : std::as_const(snapshots)) {
        if (!snap.provider || (snap.isProviderObject && !snap.providerObject)) {
            continue;
        }
        QList<ShortcutTableEntry> entries = snap.provider->shortcutTableEntries();
        std::stable_sort(entries.begin(), entries.end(), [](const ShortcutTableEntry& a, const ShortcutTableEntry& b) {
            return a.order < b.order;
        });
        for (ShortcutTableEntry& entry : entries) {
            if (entry.actionId.trimmed().isEmpty() && entry.label.trimmed().isEmpty()) {
                continue;
            }
            if (entry.moduleId.isEmpty()) {
                entry.moduleId = snap.moduleId;
            }
            Row row;
            row.normalizedSequence = normalizeSequence(entry.sequence);
            row.isModified = row.normalizedSequence != normalizeSequence(entry.defaultSequence);
            row.entry = std::move(entry);
            row.provider = snap.provider;
            row.providerObject = snap.providerObject;
            row.isProviderObject = snap.isProviderObject;
            nextRows.append(std::move(row));
        }
    }

    // Group non-empty normalized sequences to compute cross-module and
    // intra-module conflicts.
    QHash<QString, QList<int>> bySequence;
    QStringList sequenceOrder;
    for (int i = 0; i < nextRows.size(); ++i) {
        const QString& norm = nextRows.at(i).normalizedSequence;
        if (norm.isEmpty()) {
            continue;
        }
        auto it = bySequence.find(norm);
        if (it == bySequence.end()) {
            sequenceOrder.append(norm);
            bySequence.insert(norm, QList<int>{i});
        } else {
            it.value().append(i);
        }
    }

    QVariantList nextConflicts;
    QStringList conflictingSequences;
    QString singleConflictLabels;
    for (const QString& seq : std::as_const(sequenceOrder)) {
        const QList<int>& indices = bySequence.value(seq);
        if (indices.size() < 2) {
            continue;
        }
        conflictingSequences.append(seq);
        QVariantList rowIndices;
        QStringList labels;
        QVariantList conflictEntries;
        rowIndices.reserve(indices.size());
        labels.reserve(indices.size());
        conflictEntries.reserve(indices.size());
        for (int idx : indices) {
            const ShortcutTableEntry& e = nextRows.at(idx).entry;
            const QString displayLabel = e.label.isEmpty() ? e.actionId : e.label;
            rowIndices.append(idx);
            labels.append(displayLabel);
            QVariantMap detail;
            detail.insert(QStringLiteral("row"), idx);
            detail.insert(QStringLiteral("moduleId"), e.moduleId);
            detail.insert(QStringLiteral("source"), e.source);
            detail.insert(QStringLiteral("subject"), e.subject);
            detail.insert(QStringLiteral("actionId"), e.actionId);
            detail.insert(QStringLiteral("label"), displayLabel);
            conflictEntries.append(std::move(detail));
        }
        if (conflictingSequences.size() == 1) {
            singleConflictLabels = labels.join(QStringLiteral(", "));
        }
        for (int idx : indices) {
            Row& row = nextRows[idx];
            row.hasConflict = true;
            for (int otherIdx : indices) {
                if (otherIdx == idx) {
                    continue;
                }
                const ShortcutTableEntry& other = nextRows.at(otherIdx).entry;
                row.conflictTargets.append(other.label.isEmpty() ? other.actionId : other.label);
            }
        }
        QVariantMap conflictMap;
        conflictMap.insert(QStringLiteral("sequence"), seq);
        conflictMap.insert(QStringLiteral("count"), static_cast<int>(indices.size()));
        conflictMap.insert(QStringLiteral("rows"), std::move(rowIndices));
        conflictMap.insert(QStringLiteral("labels"), std::move(labels));
        conflictMap.insert(QStringLiteral("entries"), std::move(conflictEntries));
        nextConflicts.append(std::move(conflictMap));
    }

    QString nextSummary;
    if (conflictingSequences.size() == 1) {
        nextSummary = tr("%1 is assigned to %2.").arg(conflictingSequences.first(), singleConflictLabels);
    } else if (conflictingSequences.size() > 1) {
        nextSummary = tr("%1 shortcut conflicts: %2.")
                          .arg(conflictingSequences.size())
                          .arg(conflictingSequences.join(QStringLiteral(", ")));
    }

    QStringList nextSubjects;
    for (const Row& row : std::as_const(nextRows)) {
        if (!row.entry.subject.isEmpty() && !std::ranges::contains(nextSubjects, row.entry.subject)) {
            nextSubjects.append(row.entry.subject);
        }
    }

    const qsizetype oldCount = m_rows.size();
    const bool sameSize = oldCount == nextRows.size();
    bool sameContent = sameSize;
    bool sameStructure = sameSize;
    if (sameSize) {
        for (qsizetype i = 0; i < oldCount; ++i) {
            if (!m_rows.at(i).sameContent(nextRows.at(i)) || m_rows.at(i).provider != nextRows.at(i).provider) {
                sameContent = false;
            }
            if (m_rows.at(i).entry.moduleId != nextRows.at(i).entry.moduleId
                || m_rows.at(i).entry.actionId != nextRows.at(i).entry.actionId) {
                sameStructure = false;
            }
        }
    }

    const bool conflictsDidChange = nextConflicts != m_conflicts || nextSummary != m_conflictSummary;
    const bool subjectsDidChange = nextSubjects != m_subjects;

    m_conflicts = std::move(nextConflicts);
    m_conflictSummary = std::move(nextSummary);
    m_subjects = std::move(nextSubjects);

    if (!sameContent) {
        if (sameStructure && oldCount > 0) {
            m_rows = std::move(nextRows);
            Q_EMIT dataChanged(index(0), index(static_cast<int>(m_rows.size()) - 1));
        } else {
            beginResetModel();
            m_rows = std::move(nextRows);
            endResetModel();
            if (oldCount != m_rows.size()) {
                Q_EMIT countChanged();
            }
        }
    }
    if (conflictsDidChange) {
        Q_EMIT conflictsChanged();
    }
    if (subjectsDidChange) {
        Q_EMIT subjectsChanged();
    }
}

} // namespace PhosphorControl
