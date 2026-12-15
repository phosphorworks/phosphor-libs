// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ExtensionSlotModel.h"

#include "PhosphorControl/ApplicationController.h"

#include "moduleextensionentry_p.h"

#include <QSet>
#include <QUrl>

namespace PhosphorControl {

namespace {

const QString& keyId()
{
    static const QString k(ModuleExtensionEntry::Id);
    return k;
}
const QString& keyModuleId()
{
    static const QString k(ModuleExtensionEntry::ModuleId);
    return k;
}
const QString& keyModuleName()
{
    static const QString k(ModuleExtensionEntry::ModuleName);
    return k;
}
const QString& keyName()
{
    static const QString k(ModuleExtensionEntry::Name);
    return k;
}
const QString& keyModulePageId()
{
    static const QString k(ModuleExtensionEntry::ModulePageId);
    return k;
}
const QString& keyQmlSource()
{
    static const QString k(ModuleExtensionEntry::QmlSource);
    return k;
}
const QString& keyDomain()
{
    static const QString k(ModuleExtensionEntry::Domain);
    return k;
}
const QString& keyModuleFailed()
{
    static const QString k(ModuleExtensionEntry::ModuleFailed);
    return k;
}
const QString& keyDisabledAfterCrash()
{
    static const QString k(ModuleExtensionEntry::DisabledAfterCrash);
    return k;
}
const QString& keyError()
{
    static const QString k(ModuleExtensionEntry::Error);
    return k;
}

QString entryId(const QVariantMap& entry)
{
    return entry.value(keyId()).toString();
}

QObject* entryDomain(const QVariantMap& entry)
{
    return entry.value(keyDomain()).value<QObject*>();
}

} // namespace

ExtensionSlotModel::ExtensionSlotModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

ApplicationController* ExtensionSlotModel::settingsApp() const
{
    return m_settingsApp.data();
}

void ExtensionSlotModel::setSettingsApp(ApplicationController* settingsApp)
{
    if (m_settingsApp == settingsApp) {
        return;
    }
    if (m_settingsApp) {
        disconnect(m_settingsApp, nullptr, this, nullptr);
    }
    m_settingsApp = settingsApp;
    if (m_settingsApp) {
        connect(m_settingsApp, &ApplicationController::extensionsChanged, this, [this](const QString& pageId) {
            if (pageId == m_pageId) {
                refresh();
            }
        });
        connect(m_settingsApp, &QObject::destroyed, this, [this]() {
            m_settingsApp = nullptr;
            refresh();
            Q_EMIT settingsAppChanged();
        });
    }
    Q_EMIT settingsAppChanged();
    refresh();
}

QString ExtensionSlotModel::pageId() const
{
    return m_pageId;
}

void ExtensionSlotModel::setPageId(const QString& pageId)
{
    if (m_pageId == pageId) {
        return;
    }
    m_pageId = pageId;
    Q_EMIT pageIdChanged();
    refresh();
}

QString ExtensionSlotModel::slotId() const
{
    return m_slot;
}

void ExtensionSlotModel::setSlotId(const QString& slot)
{
    if (m_slot == slot) {
        return;
    }
    m_slot = slot;
    Q_EMIT slotIdChanged();
    refresh();
}

int ExtensionSlotModel::count() const
{
    return static_cast<int>(m_rows.size());
}

int ExtensionSlotModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant ExtensionSlotModel::data(const QModelIndex& index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return QVariant();
    }
    const Row& row = m_rows.at(index.row());
    const QVariantMap& entry = row.entry;
    switch (role) {
    case ExtensionIdRole:
        return entryId(entry);
    case ModuleIdRole:
        return entry.value(keyModuleId()).toString();
    case ModuleNameRole:
        return entry.value(keyModuleName()).toString();
    case NameRole:
        return entry.value(keyName()).toString();
    case ModulePageIdRole:
        return entry.value(keyModulePageId()).toString();
    case QmlSourceRole:
        return entry.value(keyQmlSource()).toUrl();
    case DomainRole:
        return QVariant::fromValue<QObject*>(row.domain.data());
    case FailedRole:
        return entry.contains(keyError());
    case ModuleFailedRole:
        return entry.value(keyModuleFailed()).toBool();
    case DisabledAfterCrashRole:
        return entry.value(keyDisabledAfterCrash()).toBool();
    case ErrorRole:
        return entry.value(keyError()).toString();
    default:
        return QVariant();
    }
}

QHash<int, QByteArray> ExtensionSlotModel::roleNames() const
{
    static const QHash<int, QByteArray> roles = {
        {ExtensionIdRole, QByteArrayLiteral("extensionId")},
        {ModuleIdRole, QByteArrayLiteral("moduleId")},
        {ModuleNameRole, QByteArrayLiteral("moduleName")},
        {NameRole, QByteArrayLiteral("name")},
        {ModulePageIdRole, QByteArrayLiteral("modulePageId")},
        {QmlSourceRole, QByteArrayLiteral("qmlSource")},
        {DomainRole, QByteArrayLiteral("domain")},
        {FailedRole, QByteArrayLiteral("failed")},
        {ModuleFailedRole, QByteArrayLiteral("moduleFailed")},
        {DisabledAfterCrashRole, QByteArrayLiteral("disabledAfterCrash")},
        {ErrorRole, QByteArrayLiteral("error")},
    };
    return roles;
}

void ExtensionSlotModel::refresh()
{
    if (m_refreshing) {
        m_refreshPending = true;
        return;
    }
    m_refreshing = true;
    do {
        m_refreshPending = false;
        QList<QVariantMap> next;
        if (m_settingsApp && !m_pageId.isEmpty()) {
            const QVariantList listed = m_settingsApp->extensionsFor(m_pageId, m_slot);
            for (const QVariant& entry : listed) {
                next.append(entry.toMap());
            }
        }
        applyList(next);
    } while (m_refreshPending);
    m_refreshing = false;
}

void ExtensionSlotModel::applyList(const QList<QVariantMap>& next)
{
    const int countBefore = count();

    // Rows whose section is gone.
    QSet<QString> nextIds;
    for (const QVariantMap& entry : std::as_const(next)) {
        nextIds.insert(entryId(entry));
    }
    for (qsizetype row = m_rows.size() - 1; row >= 0; --row) {
        if (!nextIds.contains(entryId(m_rows.at(row).entry))) {
            beginRemoveRows(QModelIndex(), static_cast<int>(row), static_cast<int>(row));
            m_rows.removeAt(row);
            endRemoveRows();
        }
    }
    // Then walk the new order: keep a row that is in place, move one that is
    // further down, insert one that is new. A kept row keeps its delegate.
    for (qsizetype row = 0; row < next.size(); ++row) {
        const QVariantMap& wanted = next.at(row);
        const QString id = entryId(wanted);
        qsizetype found = -1;
        for (qsizetype candidate = row; candidate < m_rows.size(); ++candidate) {
            if (entryId(m_rows.at(candidate).entry) == id) {
                found = candidate;
                break;
            }
        }
        if (found < 0) {
            beginInsertRows(QModelIndex(), static_cast<int>(row), static_cast<int>(row));
            m_rows.insert(row, Row{wanted, entryDomain(wanted)});
            endInsertRows();
            continue;
        }
        if (found != row) {
            beginMoveRows(QModelIndex(), static_cast<int>(found), static_cast<int>(found), QModelIndex(),
                          static_cast<int>(row));
            m_rows.move(found, row);
            endMoveRows();
        }
        if (m_rows.at(row).entry != wanted) {
            m_rows[row] = Row{wanted, entryDomain(wanted)};
            const QModelIndex changed = index(static_cast<int>(row));
            Q_EMIT dataChanged(changed, changed);
        }
    }
    // Rows left over past the end: an id listed twice before and once now.
    if (m_rows.size() > next.size()) {
        beginRemoveRows(QModelIndex(), static_cast<int>(next.size()), static_cast<int>(m_rows.size() - 1));
        m_rows.resize(next.size());
        endRemoveRows();
    }
    if (count() != countBefore) {
        Q_EMIT countChanged();
    }
}

} // namespace PhosphorControl
