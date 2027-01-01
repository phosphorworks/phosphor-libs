// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/TabExtensionModel.h"

#include "PhosphorControl/ApplicationController.h"

#include "moduleextensionentry_p.h"

#include <QLoggingCategory>
#include <QMetaType>
#include <QSet>

#include <algorithm>
#include <utility>

namespace PhosphorControl {

namespace {

Q_LOGGING_CATEGORY(lcTabExtensionModel, "phosphorcontrol.tabextensionmodel")

QVariant firstPresent(const QVariantMap& map, const QString& primary, const QString& alias)
{
    if (const auto it = map.constFind(primary); it != map.cend()) {
        return *it;
    }
    if (const auto it = map.constFind(alias); it != map.cend()) {
        return *it;
    }
    return {};
}

QUrl parseUrl(const QVariant& value)
{
    if (value.metaType() == QMetaType::fromType<QUrl>()) {
        return value.toUrl();
    }
    if (value.metaType() == QMetaType::fromType<QString>()) {
        const QString text = value.toString();
        return text.isEmpty() ? QUrl() : QUrl(text);
    }
    return {};
}

QQmlComponent* parseComponent(const QVariant& value)
{
    if (auto* const component = value.value<QQmlComponent*>()) {
        return component;
    }
    return qobject_cast<QQmlComponent*>(value.value<QObject*>());
}

} // namespace

TabExtensionModel::TabExtensionModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

ApplicationController* TabExtensionModel::settingsApp() const
{
    return m_settingsApp.data();
}

void TabExtensionModel::setSettingsApp(ApplicationController* settingsApp)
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
            QPointer<TabExtensionModel> guard(this);
            m_settingsApp = nullptr;
            Q_EMIT settingsAppChanged();
            if (guard) {
                refresh();
            }
        });
    }
    QPointer<TabExtensionModel> guard(this);
    Q_EMIT settingsAppChanged();
    if (guard) {
        refresh();
    }
}

QString TabExtensionModel::pageId() const
{
    return m_pageId;
}

void TabExtensionModel::setPageId(const QString& pageId)
{
    if (m_pageId == pageId) {
        return;
    }
    m_pageId = pageId;
    QPointer<TabExtensionModel> guard(this);
    Q_EMIT pageIdChanged();
    if (guard) {
        refresh();
    }
}

QString TabExtensionModel::slotId() const
{
    return m_slot;
}

void TabExtensionModel::setSlotId(const QString& slot)
{
    if (m_slot == slot) {
        return;
    }
    m_slot = slot;
    QPointer<TabExtensionModel> guard(this);
    Q_EMIT slotIdChanged();
    if (guard) {
        refresh();
    }
}

QList<TabExtensionModel::BuiltInTab> TabExtensionModel::builtInTabs() const
{
    return m_builtInTabs;
}

void TabExtensionModel::setBuiltInTabs(const QList<BuiltInTab>& tabs)
{
    QList<BuiltInTab> sanitized;
    sanitized.reserve(tabs.size());
    QSet<QString> seenIds;
    seenIds.reserve(tabs.size());
    for (const BuiltInTab& tab : tabs) {
        if (tab.tabId.isEmpty()) {
            qCWarning(lcTabExtensionModel) << "TabExtensionModel: ignoring a built-in tab with an empty tabId";
            continue;
        }
        if (seenIds.contains(tab.tabId)) {
            qCWarning(lcTabExtensionModel) << "TabExtensionModel: ignoring duplicate built-in tabId" << tab.tabId;
            continue;
        }
        seenIds.insert(tab.tabId);
        sanitized.append(tab);
    }
    if (m_builtInTabs == sanitized) {
        return;
    }
    m_builtInTabs = std::move(sanitized);
    QPointer<TabExtensionModel> guard(this);
    Q_EMIT builtInTabsChanged();
    if (guard) {
        refresh();
    }
}

QVariantList TabExtensionModel::builtInTabsVariant() const
{
    QVariantList result;
    result.reserve(m_builtInTabs.size());
    for (const BuiltInTab& tab : std::as_const(m_builtInTabs)) {
        QVariantMap map;
        map.insert(QStringLiteral("tabId"), tab.tabId);
        map.insert(QStringLiteral("title"), tab.title);
        map.insert(QStringLiteral("iconName"), tab.icon);
        map.insert(QStringLiteral("order"), tab.order);
        map.insert(QStringLiteral("qmlSource"), tab.qmlSource);
        map.insert(QStringLiteral("tabComponent"), QVariant::fromValue<QQmlComponent*>(tab.component.data()));
        map.insert(QStringLiteral("initialProperties"), tab.properties);
        map.insert(QStringLiteral("tabVisible"), tab.visible);
        map.insert(QStringLiteral("tabEnabled"), tab.enabled);
        result.append(map);
    }
    return result;
}

void TabExtensionModel::setBuiltInTabsVariant(const QVariantList& tabs)
{
    QList<BuiltInTab> parsed;
    parsed.reserve(tabs.size());
    for (const QVariant& item : tabs) {
        if (!item.canConvert<QVariantMap>()) {
            qCWarning(lcTabExtensionModel) << "TabExtensionModel: ignoring a builtInTabs entry that is not an object";
            continue;
        }
        const QVariantMap map = item.toMap();
        BuiltInTab tab;
        tab.tabId = firstPresent(map, QStringLiteral("tabId"), QStringLiteral("id")).toString();
        tab.title = firstPresent(map, QStringLiteral("title"), QStringLiteral("name")).toString();
        tab.icon = firstPresent(map, QStringLiteral("iconName"), QStringLiteral("icon")).toString();
        tab.order = map.value(QStringLiteral("order"), 0).toInt();
        tab.qmlSource = parseUrl(firstPresent(map, QStringLiteral("qmlSource"), QStringLiteral("source")));
        tab.component = parseComponent(firstPresent(map, QStringLiteral("tabComponent"), QStringLiteral("component")));
        tab.properties = firstPresent(map, QStringLiteral("initialProperties"), QStringLiteral("properties")).toMap();
        const QVariant visible = firstPresent(map, QStringLiteral("tabVisible"), QStringLiteral("visible"));
        tab.visible = visible.isValid() ? visible.toBool() : true;
        const QVariant enabled = firstPresent(map, QStringLiteral("tabEnabled"), QStringLiteral("enabled"));
        tab.enabled = enabled.isValid() ? enabled.toBool() : true;
        parsed.append(std::move(tab));
    }
    setBuiltInTabs(parsed);
}

int TabExtensionModel::count() const
{
    return static_cast<int>(m_rows.size());
}

int TabExtensionModel::extensionCount() const
{
    return m_extensionCount;
}

int TabExtensionModel::indexOfTab(const QString& tabId) const
{
    for (qsizetype row = 0; row < m_rows.size(); ++row) {
        if (m_rows.at(row).tabId == tabId) {
            return static_cast<int>(row);
        }
    }
    return -1;
}

QString TabExtensionModel::tabIdAt(int row) const
{
    if (row < 0 || row >= count()) {
        return QString();
    }
    return m_rows.at(row).tabId;
}

bool TabExtensionModel::hasTab(const QString& tabId) const
{
    return indexOfTab(tabId) >= 0;
}

int TabExtensionModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant TabExtensionModel::data(const QModelIndex& index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return QVariant();
    }
    const Row& row = m_rows.at(index.row());
    switch (role) {
    case TabIdRole:
        return row.tabId;
    case TitleRole:
        return row.title;
    case IconRole:
        return row.icon;
    case OrderRole:
        return row.order;
    case IsExtensionRole:
        return row.isExtension;
    case QmlSourceRole:
        return row.qmlSource;
    case TabComponentRole:
        return QVariant::fromValue<QQmlComponent*>(row.component.data());
    case InitialPropertiesRole:
        return row.properties;
    case TabVisibleRole:
        return row.visible;
    case TabEnabledRole:
        return row.enabled;
    case ExtensionIdRole:
        return row.extensionId;
    case ModuleIdRole:
        return row.moduleId;
    case ModuleNameRole:
        return row.moduleName;
    case ModulePageIdRole:
        return row.modulePageId;
    case ModulePageActionRole:
        return row.modulePageAction;
    case DomainRole:
        return QVariant::fromValue<QObject*>(row.domain.data());
    case FailedRole:
        return row.failed;
    case ModuleFailedRole:
        return row.moduleFailed;
    case DisabledAfterCrashRole:
        return row.disabledAfterCrash;
    case ErrorRole:
        return row.error;
    default:
        return QVariant();
    }
}

QHash<int, QByteArray> TabExtensionModel::roleNames() const
{
    static const QHash<int, QByteArray> roles = {
        {TabIdRole, QByteArrayLiteral("tabId")},
        {TitleRole, QByteArrayLiteral("title")},
        {IconRole, QByteArrayLiteral("iconName")},
        {OrderRole, QByteArrayLiteral("order")},
        {IsExtensionRole, QByteArrayLiteral("isExtension")},
        {QmlSourceRole, QByteArrayLiteral("qmlSource")},
        {TabComponentRole, QByteArrayLiteral("tabComponent")},
        {InitialPropertiesRole, QByteArrayLiteral("initialProperties")},
        {TabVisibleRole, QByteArrayLiteral("tabVisible")},
        {TabEnabledRole, QByteArrayLiteral("tabEnabled")},
        {ExtensionIdRole, QByteArrayLiteral("extensionId")},
        {ModuleIdRole, QByteArrayLiteral("moduleId")},
        {ModuleNameRole, QByteArrayLiteral("moduleName")},
        {ModulePageIdRole, QByteArrayLiteral("modulePageId")},
        {ModulePageActionRole, QByteArrayLiteral("modulePageAction")},
        {DomainRole, QByteArrayLiteral("domain")},
        {FailedRole, QByteArrayLiteral("failed")},
        {ModuleFailedRole, QByteArrayLiteral("moduleFailed")},
        {DisabledAfterCrashRole, QByteArrayLiteral("disabledAfterCrash")},
        {ErrorRole, QByteArrayLiteral("error")},
    };
    return roles;
}

QList<int> TabExtensionModel::changedRolesFor(const Row& current, const Row& wanted)
{
    QList<int> roles;
    if (current.tabId != wanted.tabId) {
        roles.append(TabIdRole);
    }
    if (current.title != wanted.title) {
        roles.append(TitleRole);
    }
    if (current.icon != wanted.icon) {
        roles.append(IconRole);
    }
    if (current.order != wanted.order) {
        roles.append(OrderRole);
    }
    if (current.isExtension != wanted.isExtension) {
        roles.append(IsExtensionRole);
    }
    if (current.qmlSource != wanted.qmlSource) {
        roles.append(QmlSourceRole);
    }
    if (current.component != wanted.component) {
        roles.append(TabComponentRole);
    }
    if (current.properties != wanted.properties) {
        roles.append(InitialPropertiesRole);
    }
    if (current.visible != wanted.visible) {
        roles.append(TabVisibleRole);
    }
    if (current.enabled != wanted.enabled) {
        roles.append(TabEnabledRole);
    }
    if (current.extensionId != wanted.extensionId) {
        roles.append(ExtensionIdRole);
    }
    if (current.moduleId != wanted.moduleId) {
        roles.append(ModuleIdRole);
    }
    if (current.moduleName != wanted.moduleName) {
        roles.append(ModuleNameRole);
    }
    if (current.modulePageId != wanted.modulePageId) {
        roles.append(ModulePageIdRole);
    }
    if (current.modulePageAction != wanted.modulePageAction) {
        roles.append(ModulePageActionRole);
    }
    if (current.domain != wanted.domain) {
        roles.append(DomainRole);
    }
    if (current.failed != wanted.failed) {
        roles.append(FailedRole);
    }
    if (current.moduleFailed != wanted.moduleFailed) {
        roles.append(ModuleFailedRole);
    }
    if (current.disabledAfterCrash != wanted.disabledAfterCrash) {
        roles.append(DisabledAfterCrashRole);
    }
    if (current.error != wanted.error) {
        roles.append(ErrorRole);
    }
    return roles;
}

void TabExtensionModel::refresh()
{
    if (m_refreshing) {
        m_refreshPending = true;
        return;
    }
    QPointer<TabExtensionModel> guard(this);
    m_refreshing = true;
    do {
        m_refreshPending = false;
        QList<Row> next;
        QSet<QString> seenIds;

        for (const BuiltInTab& tab : std::as_const(m_builtInTabs)) {
            seenIds.insert(tab.tabId);
            Row row;
            row.tabId = tab.tabId;
            row.title = tab.title;
            row.icon = tab.icon;
            row.order = tab.order;
            row.isExtension = false;
            row.qmlSource = tab.qmlSource;
            row.component = tab.component;
            row.properties = tab.properties;
            row.visible = tab.visible;
            row.enabled = tab.enabled;
            next.append(std::move(row));
        }

        if (m_settingsApp && !m_pageId.isEmpty() && !m_slot.isEmpty()) {
            const QVariantList listed = m_settingsApp->extensionsFor(m_pageId, m_slot);
            if (!guard) {
                return;
            }
            for (const QVariant& item : listed) {
                const QVariantMap entry = item.toMap();
                const QString id = entry.value(ModuleExtensionEntry::keyId()).toString();
                if (id.isEmpty()) {
                    qCWarning(lcTabExtensionModel)
                        << "TabExtensionModel: ignoring an extension tab with an empty id on" << m_pageId << m_slot;
                    continue;
                }
                if (seenIds.contains(id)) {
                    qCWarning(lcTabExtensionModel)
                        << "TabExtensionModel: ignoring duplicate tabId" << id << "on" << m_pageId << m_slot;
                    continue;
                }
                seenIds.insert(id);
                Row row;
                row.tabId = id;
                row.title = entry.value(ModuleExtensionEntry::keyName()).toString();
                row.icon = entry.value(ModuleExtensionEntry::keyIcon()).toString();
                row.order = entry.value(ModuleExtensionEntry::keyOrder()).toInt();
                row.isExtension = true;
                row.qmlSource = entry.value(ModuleExtensionEntry::keyQmlSource()).toUrl();
                row.visible = true;
                row.enabled = true;
                row.extensionId = id;
                row.moduleId = entry.value(ModuleExtensionEntry::keyModuleId()).toString();
                row.moduleName = entry.value(ModuleExtensionEntry::keyModuleName()).toString();
                row.modulePageId = entry.value(ModuleExtensionEntry::keyModulePageId()).toString();
                row.modulePageAction = entry.value(ModuleExtensionEntry::keyModulePageAction()).toString();
                row.domain = entry.value(ModuleExtensionEntry::keyDomain()).value<QObject*>();
                row.failed = entry.contains(ModuleExtensionEntry::keyError());
                row.moduleFailed = entry.value(ModuleExtensionEntry::keyModuleFailed()).toBool();
                row.disabledAfterCrash = entry.value(ModuleExtensionEntry::keyDisabledAfterCrash()).toBool();
                row.error = entry.value(ModuleExtensionEntry::keyError()).toString();
                next.append(std::move(row));
            }
        }

        std::sort(next.begin(), next.end(), [](const Row& a, const Row& b) {
            if (a.order != b.order) {
                return a.order < b.order;
            }
            if (a.isExtension != b.isExtension) {
                return !a.isExtension;
            }
            if (a.moduleId != b.moduleId) {
                return a.moduleId < b.moduleId;
            }
            return a.tabId < b.tabId;
        });

        applyList(next);
        if (!guard) {
            return;
        }
    } while (m_refreshPending);
    m_refreshing = false;
}

void TabExtensionModel::applyList(const QList<Row>& next)
{
    QPointer<TabExtensionModel> guard(this);
    const int countBefore = count();
    const int extCountBefore = m_extensionCount;

    QSet<QString> nextIds;
    nextIds.reserve(next.size());
    for (const Row& row : std::as_const(next)) {
        nextIds.insert(row.tabId);
    }

    for (qsizetype row = m_rows.size() - 1; row >= 0; --row) {
        if (!nextIds.contains(m_rows.at(row).tabId)) {
            beginRemoveRows(QModelIndex(), static_cast<int>(row), static_cast<int>(row));
            if (!guard) {
                return;
            }
            const bool wasExtension = m_rows.at(row).isExtension;
            m_rows.removeAt(row);
            if (wasExtension) {
                --m_extensionCount;
            }
            endRemoveRows();
            if (!guard) {
                return;
            }
        }
    }

    for (qsizetype row = 0; row < next.size(); ++row) {
        const Row& wanted = next.at(row);
        qsizetype found = -1;
        for (qsizetype candidate = row; candidate < m_rows.size(); ++candidate) {
            if (m_rows.at(candidate).tabId == wanted.tabId) {
                found = candidate;
                break;
            }
        }
        if (found < 0) {
            beginInsertRows(QModelIndex(), static_cast<int>(row), static_cast<int>(row));
            if (!guard) {
                return;
            }
            m_rows.insert(row, wanted);
            if (wanted.isExtension) {
                ++m_extensionCount;
            }
            endInsertRows();
            if (!guard) {
                return;
            }
            continue;
        }
        if (found != row) {
            beginMoveRows(QModelIndex(), static_cast<int>(found), static_cast<int>(found), QModelIndex(),
                          static_cast<int>(row));
            if (!guard) {
                return;
            }
            m_rows.move(found, row);
            endMoveRows();
            if (!guard) {
                return;
            }
        }
        const QList<int> changedRoles = changedRolesFor(m_rows.at(row), wanted);
        if (!changedRoles.isEmpty()) {
            const bool wasExtension = m_rows.at(row).isExtension;
            m_rows[row] = wanted;
            if (wasExtension != wanted.isExtension) {
                m_extensionCount += wanted.isExtension ? 1 : -1;
            }
            const QModelIndex changed = index(static_cast<int>(row));
            Q_EMIT dataChanged(changed, changed, changedRoles);
            if (!guard) {
                return;
            }
        }
    }

    if (m_rows.size() > next.size()) {
        beginRemoveRows(QModelIndex(), static_cast<int>(next.size()), static_cast<int>(m_rows.size() - 1));
        if (!guard) {
            return;
        }
        for (qsizetype i = next.size(); i < m_rows.size(); ++i) {
            if (m_rows.at(i).isExtension) {
                --m_extensionCount;
            }
        }
        m_rows.resize(next.size());
        endRemoveRows();
        if (!guard) {
            return;
        }
    }

    if (count() != countBefore) {
        Q_EMIT countChanged();
        if (!guard) {
            return;
        }
    }
    if (m_extensionCount != extCountBefore) {
        Q_EMIT extensionCountChanged();
    }
}

} // namespace PhosphorControl
