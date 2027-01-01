// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QAbstractListModel>
#include <QList>
#include <QPointer>
#include <QQmlComponent>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

namespace PhosphorControl {

class ApplicationController;

Q_MOC_INCLUDE("PhosphorControl/ApplicationController.h")

/// The merged, ordered tabs for a tabbed page slot: optional built-in tabs
/// declared by the page plus extension tabs resolved by
/// ApplicationController::extensionsFor(pageId, slot).
///
/// Built-in tabs and extension tabs sort together by ascending `order`. Ties
/// break with built-in tabs ahead of extension tabs, then by `moduleId`, then
/// by `tabId`. Rows are matched by `tabId`, so tabs that stay keep their
/// delegates and loaded QML while other tabs arrive, leave or change state.
///
/// Both TabExtensionSlot and custom tab bars (which render their own chrome
/// over the model) can bind to this model.
class PHOSPHORCONTROL_EXPORT TabExtensionModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(PhosphorControl::ApplicationController* settingsApp READ settingsApp WRITE setSettingsApp NOTIFY
                   settingsAppChanged)
    Q_PROPERTY(QString pageId READ pageId WRITE setPageId NOTIFY pageIdChanged)
    Q_PROPERTY(QString slot READ slotId WRITE setSlotId NOTIFY slotIdChanged)
    Q_PROPERTY(QVariantList builtInTabs READ builtInTabsVariant WRITE setBuiltInTabsVariant NOTIFY builtInTabsChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int extensionCount READ extensionCount NOTIFY extensionCountChanged)

public:
    /// One tab declared directly by the host page.
    struct BuiltInTab
    {
        /// Unique identifier for the tab (for example `"assignments"`).
        QString tabId;
        /// Display label shown on the tab button.
        QString title;
        /// Optional icon name for the tab button.
        QString icon = {};
        /// Sort order shared with extension tabs. Lower values appear first.
        int order = 0;
        /// QML URL to load for the tab body when @p component is null.
        QUrl qmlSource = {};
        /// Inline QML Component for the tab body, taking precedence over @p qmlSource.
        QPointer<QQmlComponent> component = {};
        /// Optional initial properties passed when creating the tab body.
        QVariantMap properties = {};
        /// Whether the tab is shown.
        bool visible = true;
        /// Whether the tab button is interactive.
        bool enabled = true;

        bool operator==(const BuiltInTab& other) const = default;
    };

    enum Role {
        TabIdRole = Qt::UserRole + 1,
        TitleRole,
        IconRole,
        OrderRole,
        IsExtensionRole,
        QmlSourceRole,
        TabComponentRole,
        InitialPropertiesRole,
        TabVisibleRole,
        TabEnabledRole,
        ExtensionIdRole,
        ModuleIdRole,
        ModuleNameRole,
        ModulePageIdRole,
        DomainRole,
        FailedRole,
        ModuleFailedRole,
        DisabledAfterCrashRole,
        ErrorRole,
        ModulePageActionRole,
    };
    Q_ENUM(Role)

    explicit TabExtensionModel(QObject* parent = nullptr);

    ApplicationController* settingsApp() const;
    void setSettingsApp(ApplicationController* settingsApp);

    QString pageId() const;
    void setPageId(const QString& pageId);

    /// Target extension point id on @p pageId. Defaults to `"tabs"`.
    QString slotId() const;
    void setSlotId(const QString& slot);

    QList<BuiltInTab> builtInTabs() const;
    void setBuiltInTabs(const QList<BuiltInTab>& tabs);

    QVariantList builtInTabsVariant() const;
    void setBuiltInTabsVariant(const QVariantList& tabs);

    int count() const;
    int extensionCount() const;

    /// Row index of the tab with id @p tabId, or -1.
    Q_INVOKABLE int indexOfTab(const QString& tabId) const;
    /// Tab id at @p row, or empty when out of range.
    Q_INVOKABLE QString tabIdAt(int row) const;
    /// True when the model currently contains @p tabId.
    Q_INVOKABLE bool hasTab(const QString& tabId) const;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

Q_SIGNALS:
    void settingsAppChanged();
    void pageIdChanged();
    void slotIdChanged();
    void builtInTabsChanged();
    void countChanged();
    void extensionCountChanged();

private:
    struct Row
    {
        QString tabId;
        QString title;
        QString icon;
        int order = 0;
        bool isExtension = false;
        QUrl qmlSource;
        QPointer<QQmlComponent> component;
        QVariantMap properties;
        bool visible = true;
        bool enabled = true;
        QString extensionId;
        QString moduleId;
        QString moduleName;
        QString modulePageId;
        QString modulePageAction;
        QPointer<QObject> domain;
        bool failed = false;
        bool moduleFailed = false;
        bool disabledAfterCrash = false;
        QString error;

        bool operator==(const Row& other) const = default;
    };

    static QList<int> changedRolesFor(const Row& current, const Row& wanted);
    void refresh();
    void applyList(const QList<Row>& next);

    QPointer<ApplicationController> m_settingsApp;
    QString m_pageId;
    QString m_slot = QStringLiteral("tabs");
    QList<BuiltInTab> m_builtInTabs;
    QList<Row> m_rows;
    int m_extensionCount = 0;
    bool m_refreshing = false;
    bool m_refreshPending = false;
};

} // namespace PhosphorControl
