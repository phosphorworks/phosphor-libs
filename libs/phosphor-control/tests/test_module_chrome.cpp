// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// What SettingsAppWindow shows of the state that the application or a module
// sets on the ApplicationController, through the static org.phosphor.control
// module: a passive notification for notify(), a banner for each notice, the
// switch of a page on its sidebar row (with its confirmation and the way back
// up when it goes off), the dirty badge of a row, the sidebar header and the
// unsaved changes message of the footer.

#include "simple_page.h"

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/Notice.h>
#include <PhosphorControl/PageController.h>
#include <PhosphorControl/PageToggle.h>

#include <QAccessible>
#include <QDebug>
#include <QFile>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <functional>
#include <memory>

using PhosphorControl::ApplicationController;
using PhosphorControl::Notice;
using PhosphorControl::PageToggle;
using PhosphorControlTest::SimplePage;

namespace ModuleChromeTest {

// A page whose dirty state a test sets.
class DirtyPage : public PhosphorControl::PageController
{
    Q_OBJECT
public:
    using PhosphorControl::PageController::PageController;
    bool isDirty() const override
    {
        return m_dirty;
    }
    void apply() override
    {
        setDirty(false);
        Q_EMIT applyResult(true, QString());
    }
    void discard() override
    {
        setDirty(false);
        Q_EMIT discardResult(true, QString());
    }
    void setDirty(bool dirty)
    {
        if (m_dirty == dirty) {
            return;
        }
        m_dirty = dirty;
        Q_EMIT dirtyChanged();
    }

private:
    bool m_dirty = false;
};

QQuickItem* findItem(QQuickItem* item, const std::function<bool(QQuickItem*)>& match)
{
    if (!item) {
        return nullptr;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* child : children) {
        if (match(child)) {
            return child;
        }
        if (QQuickItem* found = findItem(child, match)) {
            return found;
        }
    }
    return nullptr;
}

// The item named @p name inside the sidebar row of page @p pageId.
QQuickItem* inRow(QQuickWindow* window, const QString& pageId, const QString& name)
{
    QQuickItem* const row = findItem(window->contentItem(), [&pageId](QQuickItem* item) {
        return item->property("pageId").toString() == pageId && item->property("_depth").isValid();
    });
    if (!row) {
        return nullptr;
    }
    return findItem(row, [&name](QQuickItem* item) {
        return item->objectName() == name;
    });
}

QList<QQuickItem*> noticeBanners(QQuickWindow* window)
{
    QList<QQuickItem*> banners;
    std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
        for (QQuickItem* child : item->childItems()) {
            if (child->objectName() == QLatin1String("notice")) {
                banners.append(child);
            }
            walk(child);
        }
    };
    walk(window->contentItem());
    return banners;
}

} // namespace ModuleChromeTest

using namespace ModuleChromeTest;

class TestModuleChrome : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
        QVERIFY(m_dir.isValid());
        m_controller = std::make_unique<ApplicationController>();
        const QUrl page = writeQml(QStringLiteral("Page.qml"),
                                   "import QtQuick\nItem { property QtObject controller: null; property QtObject "
                                   "settingsApp: null }\n");
        // A group with a child that has a child, and a page beside it.
        m_controller->registerPage(new SimplePage(QStringLiteral("group"), m_controller.get()), QString(),
                                   QStringLiteral("Group"), QUrl());
        m_child = new DirtyPage(QStringLiteral("child"), m_controller.get());
        m_controller->registerPage(m_child, QStringLiteral("group"), QStringLiteral("Child"), page);
        m_controller->registerPage(new DirtyPage(QStringLiteral("child/leaf"), m_controller.get()),
                                   QStringLiteral("child"), QStringLiteral("Leaf"), page);
        m_controller->registerPage(new SimplePage(QStringLiteral("other"), m_controller.get()), QString(),
                                   QStringLiteral("Other"), page);
        m_controller->setCurrentPageId(QStringLiteral("other"));
    }

    void cleanup()
    {
        m_window.reset();
        m_engine.reset();
        m_controller.reset();
    }

    void notifyShowsAPassiveNotification()
    {
        QQuickWindow* const window = show();
        QVERIFY(window);
        const QString text = QStringLiteral("The layout could not be saved.");
        m_controller->notify(text);
        QTRY_VERIFY(findItem(window->contentItem(), [&text](QQuickItem* item) {
            return item->property("text").toString() == text;
        }));
    }

    void aNoticeShowsWhileItHasText()
    {
        auto* const notice = new Notice(m_controller.get());
        notice->setSeverity(Notice::Severity::Warning);
        QVERIFY(m_controller->addNotice(notice));
        QQuickWindow* const window = show();
        QVERIFY(window);

        // Empty: the banner is there and hidden.
        QTRY_COMPARE(noticeBanners(window).size(), 1);
        QQuickItem* const banner = noticeBanners(window).first();
        QVERIFY(!banner->isVisible());

        notice->setText(QStringLiteral("The config file cannot be read."));
        notice->setDetail(QStringLiteral("Repair it to continue."));
        QTRY_VERIFY(banner->isVisible());
        QCOMPARE(banner->property("text").toString(),
                 QStringLiteral("<qt>The config file cannot be read.<br/>Repair it to continue.</qt>"));
        // Kirigami.MessageType.Warning.
        QCOMPARE(banner->property("type").toInt(), 2);

        notice->setText(QString());
        QTRY_VERIFY(!banner->isVisible());
    }

    void aNoticeShowsItsTextAsItIs()
    {
        auto* const notice = new Notice(m_controller.get());
        QVERIFY(m_controller->addNotice(notice));
        QQuickWindow* const window = show();
        QVERIFY(window);
        QTRY_COMPARE(noticeBanners(window).size(), 1);
        QQuickItem* const banner = noticeBanners(window).first();

        // Markup in the text or the detail is escaped, so it shows as it is
        // and does not format the banner.
        notice->setText(QStringLiteral("The file <b>a & b</b> cannot be read."));
        notice->setDetail(QStringLiteral("Line 3: expected <b>."));
        QTRY_VERIFY(banner->isVisible());
        QCOMPARE(banner->property("text").toString(),
                 QStringLiteral("<qt>The file &lt;b&gt;a &amp; b&lt;/b&gt; cannot be read.<br/>Line 3: expected "
                                "&lt;b&gt;.</qt>"));
        // The label reads it as rich text, so it shows the escapes resolved.
        QQuickItem* const label = findItem(banner, [](QQuickItem* item) {
            return item->inherits("QQuickTextEdit");
        });
        QVERIFY(label);
        QString shown;
        QVERIFY(QMetaObject::invokeMethod(label, "getText", Q_RETURN_ARG(QString, shown), Q_ARG(int, 0),
                                          Q_ARG(int, label->property("length").toInt())));
        QVERIFY2(shown.contains(QStringLiteral("The file <b>a & b</b> cannot be read.")), qPrintable(shown));
        QVERIFY2(shown.contains(QStringLiteral("expected <b>.")), qPrintable(shown));
        QVERIFY2(!shown.contains(QStringLiteral("&lt;")), qPrintable(shown));
    }

    void aNoticeThatIsDestroyedLeavesWithNoError()
    {
        // init() fails the test on a warning from QML, such as a TypeError of
        // a binding that reads the null notice before the list drops it.
        auto noticeOwned = std::make_unique<Notice>(m_controller.get());
        noticeOwned->setText(QStringLiteral("The config file cannot be read."));
        noticeOwned->setDetail(QStringLiteral("Repair it to continue."));
        noticeOwned->setSeverity(Notice::Severity::Error);
        QVERIFY(m_controller->addNotice(noticeOwned.get()));
        QQuickWindow* const window = show();
        QVERIFY(window);
        QTRY_COMPARE(noticeBanners(window).size(), 1);
        QTRY_VERIFY(noticeBanners(window).first()->isVisible());

        noticeOwned.reset();
        QTRY_COMPARE(noticeBanners(window).size(), 0);
    }

    void aPageToggleShowsOnItsRowAndOnlyAsks()
    {
        auto* const toggle = new PageToggle(m_controller.get());
        toggle->setChecked(true);
        toggle->setAccessibleName(QStringLiteral("Enable Group"));
        QVERIFY(m_controller->setPageToggle(QStringLiteral("group"), toggle));
        QQuickWindow* const window = show();
        QVERIFY(window);

        QQuickItem* toggleItem = nullptr;
        QTRY_VERIFY((toggleItem = inRow(window, QStringLiteral("group"), QStringLiteral("sidebarToggle"))));
        QVERIFY(toggleItem->isVisible());
        QVERIFY(toggleItem->property("checked").toBool());
        QCOMPARE(toggleItem->property("accessibleName").toString(), QStringLiteral("Enable Group"));
        // A row with no toggle shows no switch.
        QQuickItem* const otherToggle = inRow(window, QStringLiteral("other"), QStringLiteral("sidebarToggle"));
        QVERIFY(otherToggle && !otherToggle->isVisible());

        // A flip asks the toggle, which keeps its state until its owner sets
        // it.
        QSignalSpy requested(toggle, &PageToggle::checkedRequested);
        QVERIFY(QMetaObject::invokeMethod(toggleItem, "toggled", Q_ARG(bool, false)));
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.first().first().toBool(), false);
        QVERIFY(toggleItem->property("checked").toBool());
        toggle->setChecked(false);
        QTRY_VERIFY(!toggleItem->property("checked").toBool());
        toggle->setEnabled(false);
        QTRY_VERIFY(!toggleItem->isEnabled());
        // A disabled toggle takes no request, also when the switch emits
        // toggled.
        requested.clear();
        QVERIFY(QMetaObject::invokeMethod(toggleItem, "toggled", Q_ARG(bool, true)));
        QCOMPARE(requested.count(), 0);
        // The toggle action of a screen reader reaches neither the disabled
        // switch nor the owner. Accessibility goes back to its state after.
        const bool accessibilityWasActive = QAccessible::isActive();
        const auto restoreAccessibility = qScopeGuard([accessibilityWasActive] {
            QAccessible::setActive(accessibilityWasActive);
        });
        QAccessible::setActive(true);
        QAccessibleInterface* const accessible = QAccessible::queryAccessibleInterface(toggleItem);
        QVERIFY(accessible);
        QVERIFY(accessible->actionInterface());
        accessible->actionInterface()->doAction(QAccessibleActionInterface::toggleAction());
        QCOMPARE(requested.count(), 0);
        toggle->setEnabled(true);
        QTRY_VERIFY(toggleItem->isEnabled());
        accessible->actionInterface()->doAction(QAccessibleActionInterface::toggleAction());
        QCOMPARE(requested.count(), 1);
        requested.clear();

        // A toggle set later shows too.
        auto* const late = new PageToggle(m_controller.get());
        QVERIFY(m_controller->setPageToggle(QStringLiteral("other"), late));
        QTRY_VERIFY(otherToggle->isVisible());
    }

    void turningOffAsksFirstWhenTheToggleWantsIt()
    {
        auto* const toggle = new PageToggle(m_controller.get());
        toggle->setChecked(true);
        toggle->setUncheckConfirmation(QStringLiteral("Turning this off discards your unsaved changes."));
        QVERIFY(m_controller->setPageToggle(QStringLiteral("group"), toggle));
        QQuickWindow* const window = show();
        QVERIFY(window);
        QQuickItem* toggleItem = nullptr;
        QTRY_VERIFY((toggleItem = inRow(window, QStringLiteral("group"), QStringLiteral("sidebarToggle"))));
        QObject* const sidebar = m_window->property("sidebar").value<QObject*>();
        QVERIFY(sidebar);
        QObject* const dialog = sidebar->findChild<QObject*>(QStringLiteral("sidebarToggleConfirmDialog"));
        QVERIFY(dialog);
        QSignalSpy requested(toggle, &PageToggle::checkedRequested);

        // Turning on never asks.
        QVERIFY(QMetaObject::invokeMethod(toggleItem, "toggled", Q_ARG(bool, true)));
        QCOMPARE(requested.count(), 1);
        requested.clear();

        // Turning off asks, and a cancel sends nothing.
        QVERIFY(QMetaObject::invokeMethod(toggleItem, "toggled", Q_ARG(bool, false)));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("subtitle").toString(), toggle->uncheckConfirmation());
        QCOMPARE(dialog->property("title").toString(), QStringLiteral("Turn Off"));
        QCOMPARE(requested.count(), 0);
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QCOMPARE(requested.count(), 0);

        // The toggle can name the action, for the title and the button.
        toggle->setUncheckConfirmationAction(QStringLiteral("Discard and Turn Off"));
        QVERIFY(QMetaObject::invokeMethod(toggleItem, "toggled", Q_ARG(bool, false)));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("title").toString(), QStringLiteral("Discard and Turn Off"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QCOMPARE(requested.count(), 0);

        // A confirmation sends it.
        QVERIFY(QMetaObject::invokeMethod(toggleItem, "toggled", Q_ARG(bool, false)));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.first().first().toBool(), false);
    }

    void theSidebarLeavesAScopeWhoseToggleGoesOff()
    {
        auto* const toggle = new PageToggle(m_controller.get());
        toggle->setChecked(true);
        QVERIFY(m_controller->setPageToggle(QStringLiteral("child"), toggle));
        QQuickWindow* const window = show();
        QVERIFY(window);
        QObject* const sidebar = m_window->property("sidebar").value<QObject*>();
        QVERIFY(sidebar);
        QVERIFY(QMetaObject::invokeMethod(sidebar, "drillInto", Q_ARG(QVariant, QStringLiteral("child"))));
        QTRY_COMPARE(sidebar->property("currentParentId").toString(), QStringLiteral("child"));

        toggle->setChecked(false);
        QTRY_COMPARE(sidebar->property("currentParentId").toString(), QString());
    }

    void aRowShowsTheDirtyStateOfItsPageAndItsDescendants()
    {
        QQuickWindow* const window = show();
        QVERIFY(window);
        QObject* const sidebar = m_window->property("sidebar").value<QObject*>();
        QVERIFY(sidebar);
        QQuickItem* badge = nullptr;
        QTRY_VERIFY((badge = inRow(window, QStringLiteral("group"), QStringLiteral("sidebarDirtyBadge"))));

        // Off by default, since the application may draw its own. The wait
        // lets the queued dirtyPagesChanged run, so the badge had its chance
        // to show.
        m_child->setDirty(true);
        QTest::qWait(50);
        QVERIFY(!badge->isVisible());

        // On, the group row shows what its child holds. The group is a
        // collapsible header only when the registry says so, so it is a drill
        // parent here and shows the badge.
        sidebar->setProperty("dirtyBadges", true);
        QTRY_VERIFY(badge->isVisible());
        m_child->setDirty(false);
        QTRY_VERIFY(!badge->isVisible());
    }

    void theControllersSidebarHeaderShowsUnlessTheAppSetsOne()
    {
        const QUrl header = writeQml(QStringLiteral("Header.qml"),
                                     "import QtQuick\nItem { objectName: \"moduleHeader\"; implicitHeight: 20\n"
                                     "    required property QtObject headerObject\n"
                                     "    property QtObject settingsApp: null }\n");
        auto* const object = new QObject(m_controller.get());
        object->setObjectName(QStringLiteral("headerObject"));
        QVERIFY(m_controller->setSidebarHeader(header, object));
        QQuickWindow* const window = show();
        QVERIFY(window);

        QQuickItem* item = nullptr;
        QTRY_VERIFY((item = findItem(window->contentItem(), [](QQuickItem* candidate) {
                         return candidate->objectName() == QLatin1String("moduleHeader");
                     })));
        QCOMPARE(item->property("headerObject").value<QObject*>(), object);
        QCOMPARE(item->property("settingsApp").value<QObject*>(), m_controller.get());

        // An empty URL removes it.
        QVERIFY(m_controller->setSidebarHeader(QUrl(), nullptr));
        QTRY_VERIFY(!findItem(window->contentItem(), [](QQuickItem* candidate) {
            return candidate->objectName() == QLatin1String("moduleHeader");
        }));
    }

    void theAppsOwnHeaderDoesNotGetTheController()
    {
        QQuickWindow* const window = show();
        QVERIFY(window);
        QObject* const sidebar = m_window->property("sidebar").value<QObject*>();
        QVERIFY(sidebar);
        // The app reaches its own header in its own way. Only the header of
        // the controller gets settingsApp.
        auto* const content = new QQmlComponent(m_engine.get(), m_window.get());
        content->setData(
            "import QtQuick\nItem { objectName: \"appHeader\"; implicitHeight: 20\n"
            "    property QtObject settingsApp: null }\n",
            QUrl(QStringLiteral("qrc:/test/AppHeader.qml")));
        QVERIFY2(content->isReady(), qPrintable(content->errorString()));
        QVERIFY(sidebar->setProperty("headerContent", QVariant::fromValue<QQmlComponent*>(content)));

        QQuickItem* item = nullptr;
        QTRY_VERIFY((item = findItem(window->contentItem(), [](QQuickItem* candidate) {
                         return candidate->objectName() == QLatin1String("appHeader");
                     })));
        QVERIFY(!item->property("settingsApp").value<QObject*>());
    }

    void theFooterShowsTheMessageOfTheModules()
    {
        auto* const message = new Notice(m_controller.get());
        QVERIFY(m_controller->addUnsavedChangesMessage(message));
        QQuickWindow* const window = show();
        QVERIFY(window);
        QQuickItem* label = nullptr;
        QTRY_VERIFY((label = findItem(window->contentItem(), [](QQuickItem* item) {
                         return item->objectName() == QLatin1String("unsavedChangesLabel");
                     })));
        QCOMPARE(label->property("text").toString(), QStringLiteral("Unsaved changes"));

        message->setText(QStringLiteral("Saving applies the profile Work."));
        QTRY_COMPARE(label->property("text").toString(), QStringLiteral("Saving applies the profile Work."));

        // The window's own message comes first.
        m_window->setProperty("unsavedChangesMessage", QStringLiteral("From the window."));
        QTRY_COMPARE(label->property("text").toString(), QStringLiteral("From the window."));
    }

    void moduleHeaderControlsRenderAndCleanUp()
    {
        const QUrl withObj = writeQml(QStringLiteral("HeaderCtrlObj.qml"),
                                      "import QtQuick\nItem { objectName: \"hdrWithObj\"; implicitWidth: 60; "
                                      "implicitHeight: 24\n"
                                      "    required property QtObject headerObject\n"
                                      "    property QtObject settingsApp: null }\n");
        const QUrl withoutObj = writeQml(QStringLiteral("HeaderCtrlPlain.qml"),
                                         "import QtQuick\nItem { objectName: \"hdrPlain\"; implicitWidth: 40; "
                                         "implicitHeight: 20\n"
                                         "    property QtObject settingsApp: null }\n");
        const QUrl bare = writeQml(QStringLiteral("HeaderCtrlBare.qml"),
                                   "import QtQuick\nItem { objectName: \"hdrBare\"; implicitWidth: 30; "
                                   "implicitHeight: 18 }\n");
        auto obj = std::make_unique<QObject>(m_controller.get());
        obj->setObjectName(QStringLiteral("hdrState"));
        QObject owner;
        QVERIFY(m_controller->addHeaderControl(QStringLiteral("beta"), withoutObj, nullptr, 20, &owner));
        QVERIFY(m_controller->addHeaderControl(QStringLiteral("alpha"), withObj, obj.get(), 10, &owner));
        QVERIFY(m_controller->addHeaderControl(QStringLiteral("gamma"), bare, nullptr, 30, &owner));
        QCOMPARE(m_controller->headerControls().size(), 3);
        QCOMPARE(m_controller->headerControls().at(0).moduleId, QStringLiteral("alpha"));
        QCOMPARE(m_controller->headerControls().at(1).moduleId, QStringLiteral("beta"));
        QCOMPARE(m_controller->headerControls().at(2).moduleId, QStringLiteral("gamma"));

        QQuickWindow* const window = show();
        QVERIFY(window);

        QQuickItem* itemObj = nullptr;
        QQuickItem* itemPlain = nullptr;
        QQuickItem* itemBare = nullptr;
        QTRY_VERIFY((itemObj = findItem(window->contentItem(), [](QQuickItem* candidate) {
                         return candidate->objectName() == QLatin1String("hdrWithObj");
                     })));
        QTRY_VERIFY((itemPlain = findItem(window->contentItem(), [](QQuickItem* candidate) {
                         return candidate->objectName() == QLatin1String("hdrPlain");
                     })));
        QTRY_VERIFY((itemBare = findItem(window->contentItem(), [](QQuickItem* candidate) {
                         return candidate->objectName() == QLatin1String("hdrBare");
                     })));
        QCOMPARE(itemObj->property("headerObject").value<QObject*>(), obj.get());
        QCOMPARE(itemObj->property("settingsApp").value<QObject*>(), m_controller.get());
        QCOMPARE(itemPlain->property("settingsApp").value<QObject*>(), m_controller.get());

        // Destroying alpha's object removes alpha without recreating untouched
        // controls (beta and gamma keep the same QQuickItem instances).
        const QPointer<QQuickItem> plainGuard(itemPlain);
        const QPointer<QQuickItem> bareGuard(itemBare);
        obj.reset();
        QTRY_VERIFY(!findItem(window->contentItem(), [](QQuickItem* candidate) {
            return candidate->objectName() == QLatin1String("hdrWithObj");
        }));
        QCOMPARE(m_controller->headerControls().size(), 2);
        QCOMPARE(plainGuard.data(), itemPlain);
        QCOMPARE(bareGuard.data(), itemBare);

        // Self-hiding every mounted header control collapses headerBand to 0
        // height without latching it hidden, and re-showing expands it again.
        QQuickItem* const controlLoader = itemPlain->parentItem();
        QVERIFY(controlLoader);
        QQuickItem* const trailingGroup = controlLoader->parentItem();
        QVERIFY(trailingGroup);
        QQuickItem* const extrasRow = trailingGroup->parentItem();
        QVERIFY(extrasRow);
        QQuickItem* const headerBand = extrasRow->parentItem();
        QVERIFY(headerBand);
        QVERIFY(headerBand->property("_hasVisibleTrailing").toBool());
        QVERIFY(headerBand->implicitHeight() > 0.0);

        itemPlain->setVisible(false);
        itemBare->setVisible(false);
        QTRY_COMPARE(headerBand->implicitHeight(), 0.0);
        QVERIFY(headerBand->isVisible());

        itemPlain->setVisible(true);
        QTRY_VERIFY(headerBand->implicitHeight() > 0.0);

        // Removing by owner cleans up the remaining controls.
        m_controller->removeHeaderControlsForOwner(&owner);
        QTRY_VERIFY(!findItem(window->contentItem(), [](QQuickItem* candidate) {
            return candidate->objectName() == QLatin1String("hdrPlain");
        }));
        QTRY_VERIFY(!findItem(window->contentItem(), [](QQuickItem* candidate) {
            return candidate->objectName() == QLatin1String("hdrBare");
        }));
        QVERIFY(m_controller->headerControls().isEmpty());
    }

private:
    QUrl writeQml(const QString& name, const QByteArray& body)
    {
        QFile file(m_dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(body) != body.size()) {
            return QUrl();
        }
        return QUrl::fromLocalFile(file.fileName());
    }

    QQuickWindow* show()
    {
        m_engine = std::make_unique<QQmlEngine>();
        QQmlComponent component(m_engine.get());
        component.setData(
            "import QtQuick\nimport org.phosphor.control\nSettingsAppWindow { width: 1000; height: 700 }\n",
            QUrl(QStringLiteral("qrc:/test/Window.qml")));
        m_window.reset(component.createWithInitialProperties(
            {{QStringLiteral("controller"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        if (!m_window) {
            qWarning().noquote() << component.errorString();
            return nullptr;
        }
        auto* const window = qobject_cast<QQuickWindow*>(m_window.get());
        if (!window) {
            return nullptr;
        }
        window->show();
        if (!QTest::qWaitForWindowExposed(window)) {
            return nullptr;
        }
        return window;
    }

    QTemporaryDir m_dir;
    std::unique_ptr<ApplicationController> m_controller;
    DirtyPage* m_child = nullptr;
    std::unique_ptr<QQmlEngine> m_engine;
    std::unique_ptr<QObject> m_window;
};

QTEST_MAIN(TestModuleChrome)
#include "test_module_chrome.moc"
