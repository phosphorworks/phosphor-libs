// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ExtForeignToplevelList against an in-process libwayland server serving
// ext_foreign_toplevel_list_v1 over a socket pair.

#include <PhosphorWayland/ExtForeignToplevelList.h>

#include "FakeWaylandServer.h"
#include "ext-foreign-toplevel-list-v1-server-protocol.h"

#include <QCoreApplication>
#include <QList>
#include <QPointer>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>

#include <wayland-client.h>
#include <wayland-server.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

using PhosphorWayland::ExtForeignToplevelHandle;
using PhosphorWayland::ExtForeignToplevelList;

namespace {

class FakeToplevelCompositor : public FakeWaylandServer
{
public:
    struct HandleRecord
    {
        FakeToplevelCompositor* compositor = nullptr;
        wl_resource* resource = nullptr;
    };

    ~FakeToplevelCompositor()
    {
        shutdown();
        withdrawAllListGlobals();
    }

    wl_global* advertiseListGlobal()
    {
        wl_global* g = wl_global_create(display, &ext_foreign_toplevel_list_v1_interface, 1, this,
                                        &FakeToplevelCompositor::bindList);
        listGlobals.push_back(g);
        return g;
    }

    void withdrawListGlobal(wl_global* global)
    {
        if (std::erase(listGlobals, global) > 0) {
            wl_global_destroy(global);
        }
    }

    void withdrawAllListGlobals()
    {
        for (wl_global* g : std::exchange(listGlobals, {})) {
            wl_global_destroy(g);
        }
    }

    wl_resource* sendNewToplevel(const char* identifier, const char* title, const char* appId, bool sendDone = true)
    {
        if (!listRes) {
            return nullptr;
        }
        wl_resource* hres = wl_resource_create(client, &ext_foreign_toplevel_handle_v1_interface, 1, 0);
        auto rec = std::make_unique<HandleRecord>(HandleRecord{this, hres});
        HandleRecord* raw = rec.get();
        handles.push_back(std::move(rec));

        static constexpr struct ext_foreign_toplevel_handle_v1_interface kHandleImpl = {
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(hres, &kHandleImpl, raw, [](wl_resource* resource) {
            auto* r = static_cast<HandleRecord*>(wl_resource_get_user_data(resource));
            if (r && r->compositor) {
                r->resource = nullptr;
                ++r->compositor->handlesDestroyed;
                r->compositor->destroyOrder.push_back(QStringLiteral("handle"));
            }
        });
        ++handlesCreated;

        ext_foreign_toplevel_list_v1_send_toplevel(listRes, hres);
        if (identifier) {
            ext_foreign_toplevel_handle_v1_send_identifier(hres, identifier);
        }
        if (title) {
            ext_foreign_toplevel_handle_v1_send_title(hres, title);
        }
        if (appId) {
            ext_foreign_toplevel_handle_v1_send_app_id(hres, appId);
        }
        if (sendDone) {
            ext_foreign_toplevel_handle_v1_send_done(hres);
        }
        return hres;
    }

    void sendFinished()
    {
        if (listRes) {
            ext_foreign_toplevel_list_v1_send_finished(listRes);
        }
    }

    std::vector<wl_global*> listGlobals;
    wl_resource* listRes = nullptr;
    std::vector<std::unique_ptr<HandleRecord>> handles;

    bool sendOrphanOnStop = false;
    bool autoFinishOnStop = true;

    int listsBound = 0;
    int listsDestroyed = 0;
    int stopCalls = 0;
    int handlesCreated = 0;
    int handlesDestroyed = 0;
    QStringList destroyOrder;

private:
    static void bindList(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<FakeToplevelCompositor*>(data);
        wl_resource* res =
            wl_resource_create(wlClient, &ext_foreign_toplevel_list_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_foreign_toplevel_list_v1_interface kListImpl = {
            .stop = &FakeToplevelCompositor::handleStop,
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(res, &kListImpl, self, [](wl_resource* resource) {
            auto* comp = static_cast<FakeToplevelCompositor*>(wl_resource_get_user_data(resource));
            if (comp) {
                if (comp->listRes == resource) {
                    comp->listRes = nullptr;
                }
                ++comp->listsDestroyed;
                comp->destroyOrder.push_back(QStringLiteral("list"));
            }
        });
        self->listRes = res;
        ++self->listsBound;
    }

    static void handleStop(wl_client*, wl_resource* resource)
    {
        auto* self = static_cast<FakeToplevelCompositor*>(wl_resource_get_user_data(resource));
        if (!self) {
            return;
        }
        ++self->stopCalls;
        if (self->sendOrphanOnStop) {
            self->sendNewToplevel("orphan-1", "Orphan", "org.example.Orphan", true);
        }
        if (self->autoFinishOnStop) {
            ext_foreign_toplevel_list_v1_send_finished(resource);
        }
    }
};

} // namespace

class TestExtForeignToplevelList : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void inertWhenOffscreenOrNullDisplay()
    {
        ExtForeignToplevelList offscreen;
        QVERIFY(!offscreen.isAvailable());
        QVERIFY(!offscreen.isFinished());
        QVERIFY(offscreen.toplevels().isEmpty());
        QCOMPARE(offscreen.findByIdentifier(QStringLiteral("id-1")), nullptr);
        offscreen.stop();

        ExtForeignToplevelList nullDisplay(nullptr, nullptr);
        QVERIFY(!nullDisplay.isAvailable());
        QVERIFY(!nullDisplay.isFinished());
        QVERIFY(nullDisplay.toplevels().isEmpty());
    }

    void unavailableWhenGlobalAbsent()
    {
        FakeToplevelCompositor comp;
        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QSignalSpy availSpy(&list, &ExtForeignToplevelList::availableChanged);
        QVERIFY(comp.pump());

        QVERIFY(!list.isAvailable());
        QCOMPARE(availSpy.count(), 0);
        QCOMPARE(comp.listsBound, 0);
    }

    void atomicInitialCommitAndLookup()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QSignalSpy availSpy(&list, &ExtForeignToplevelList::availableChanged);
        QSignalSpy addedSpy(&list, &ExtForeignToplevelList::toplevelAdded);
        QVERIFY(comp.pump());

        QVERIFY(list.isAvailable());
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(availSpy.at(0).at(0).toBool(), true);

        // Send handle without done yet: must NOT be published before done.
        wl_resource* h1 = comp.sendNewToplevel("win-001", "Document.txt", "org.example.Editor", false);
        QVERIFY(h1 != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(addedSpy.count(), 0);
        QVERIFY(list.toplevels().isEmpty());
        QCOMPARE(list.findByIdentifier(QStringLiteral("win-001")), nullptr);

        // Deliver done -> handle appears with all properties already committed.
        ext_foreign_toplevel_handle_v1_send_done(h1);
        QVERIFY(comp.pump());
        QCOMPARE(addedSpy.count(), 1);
        QCOMPARE(list.toplevels().size(), 1);

        auto* handle = list.toplevels().first();
        QVERIFY(handle != nullptr);
        QCOMPARE(handle->identifier(), QStringLiteral("win-001"));
        QCOMPARE(handle->title(), QStringLiteral("Document.txt"));
        QCOMPARE(handle->appId(), QStringLiteral("org.example.Editor"));
        QVERIFY(!handle->isClosed());
        QVERIFY(handle->rawHandle() != nullptr);
        QCOMPARE(list.findByIdentifier(QStringLiteral("win-001")), handle);
    }

    void atomicUpdatesCommitOnDoneOnlyAndReindexIdentifier()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        wl_resource* h1 = comp.sendNewToplevel("win-002", "Initial", "org.example.App", true);
        QVERIFY(h1 != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(list.toplevels().size(), 1);
        ExtForeignToplevelHandle* handle = list.toplevels().first();
        QVERIFY(handle != nullptr);

        QSignalSpy idSpy(handle, &ExtForeignToplevelHandle::identifierChanged);
        QSignalSpy titleSpy(handle, &ExtForeignToplevelHandle::titleChanged);
        QSignalSpy appIdSpy(handle, &ExtForeignToplevelHandle::appIdChanged);
        QSignalSpy doneSpy(handle, &ExtForeignToplevelHandle::done);

        // Observe atomic batch inside titleChanged: appId must already reflect the new value.
        QString appIdSeenInTitleSlot;
        connect(handle, &ExtForeignToplevelHandle::titleChanged, handle, [&] {
            appIdSeenInTitleSlot = handle->appId();
        });

        ext_foreign_toplevel_handle_v1_send_title(h1, "Updated Title");
        ext_foreign_toplevel_handle_v1_send_app_id(h1, "org.example.Renamed");
        QVERIFY(comp.pump());

        // Not committed before done.
        QCOMPARE(handle->title(), QStringLiteral("Initial"));
        QCOMPARE(handle->appId(), QStringLiteral("org.example.App"));
        QCOMPARE(titleSpy.count(), 0);
        QCOMPARE(appIdSpy.count(), 0);
        QCOMPARE(doneSpy.count(), 0);

        ext_foreign_toplevel_handle_v1_send_done(h1);
        QVERIFY(comp.pump());

        QCOMPARE(handle->title(), QStringLiteral("Updated Title"));
        QCOMPARE(handle->appId(), QStringLiteral("org.example.Renamed"));
        QCOMPARE(appIdSeenInTitleSlot, QStringLiteral("org.example.Renamed"));
        QCOMPARE(titleSpy.count(), 1);
        QCOMPARE(appIdSpy.count(), 1);
        QCOMPARE(doneSpy.count(), 1);

        // Redundant same-value update emits done() but not titleChanged or appIdChanged.
        ext_foreign_toplevel_handle_v1_send_title(h1, "Updated Title");
        ext_foreign_toplevel_handle_v1_send_done(h1);
        QVERIFY(comp.pump());
        QCOMPARE(titleSpy.count(), 1);
        QCOMPARE(appIdSpy.count(), 1);
        QCOMPARE(doneSpy.count(), 2);

        // Defensive identifier change re-indexes findByIdentifier().
        ext_foreign_toplevel_handle_v1_send_identifier(h1, "win-002-reindexed");
        ext_foreign_toplevel_handle_v1_send_done(h1);
        QVERIFY(comp.pump());
        QCOMPARE(idSpy.count(), 1);
        QCOMPARE(handle->identifier(), QStringLiteral("win-002-reindexed"));
        QCOMPARE(list.findByIdentifier(QStringLiteral("win-002")), nullptr);
        QCOMPARE(list.findByIdentifier(QStringLiteral("win-002-reindexed")), handle);
    }

    void closedBeforeInitialDoneIsSilentAndClean()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QSignalSpy addedSpy(&list, &ExtForeignToplevelList::toplevelAdded);
        QSignalSpy removedSpy(&list, &ExtForeignToplevelList::toplevelRemoved);
        QVERIFY(comp.pump());

        wl_resource* h1 = comp.sendNewToplevel("win-ephemeral", "Flash", "org.example.Flash", false);
        QVERIFY(h1 != nullptr);
        ext_foreign_toplevel_handle_v1_send_closed(h1);
        QVERIFY(comp.pump());

        QCOMPARE(addedSpy.count(), 0);
        QCOMPARE(removedSpy.count(), 0);
        QVERIFY(list.toplevels().isEmpty());
        QCOMPARE(comp.handlesDestroyed, 1);
    }

    void closedAfterDoneEmitsSignalsAndDestroysProxy()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QSignalSpy removedSpy(&list, &ExtForeignToplevelList::toplevelRemoved);
        QVERIFY(comp.pump());

        wl_resource* h1 = comp.sendNewToplevel("win-close", "Closing", "org.example.Close", true);
        QVERIFY(h1 != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(list.toplevels().size(), 1);
        QPointer<ExtForeignToplevelHandle> handle(list.toplevels().first());
        QVERIFY(!handle.isNull());
        QSignalSpy closedSpy(handle.data(), &ExtForeignToplevelHandle::closedChanged);

        bool wasRemovedFromListInSlot = false;
        struct ext_foreign_toplevel_handle_v1* rawInSlot = reinterpret_cast<struct ext_foreign_toplevel_handle_v1*>(1);
        connect(&list, &ExtForeignToplevelList::toplevelRemoved, &list, [&](ExtForeignToplevelHandle* removed) {
            wasRemovedFromListInSlot = !list.toplevels().contains(removed);
            rawInSlot = removed->rawHandle();
        });

        ext_foreign_toplevel_handle_v1_send_closed(h1);
        QVERIFY(comp.pump());

        QCOMPARE(closedSpy.count(), 1);
        QCOMPARE(removedSpy.count(), 1);
        QVERIFY(wasRemovedFromListInSlot);
        QCOMPARE(rawInSlot, nullptr);
        QVERIFY(list.toplevels().isEmpty());
        QCOMPARE(list.findByIdentifier(QStringLiteral("win-close")), nullptr);
        QCOMPARE(comp.handlesDestroyed, 1);

        // Deferred delete runs on event loop pass.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(handle.isNull());
    }

    void stopIgnoresInFlightOrphansAndHandlesFinished()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();
        comp.sendOrphanOnStop = true;
        comp.autoFinishOnStop = true;

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendNewToplevel("win-keep", "Keep", "org.example.Keep", true) != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(list.toplevels().size(), 1);

        QSignalSpy addedSpy(&list, &ExtForeignToplevelList::toplevelAdded);
        QSignalSpy availSpy(&list, &ExtForeignToplevelList::availableChanged);
        QSignalSpy finishedSpy(&list, &ExtForeignToplevelList::finished);
        QSignalSpy finishedChangedSpy(&list, &ExtForeignToplevelList::finishedChanged);

        list.stop();
        list.stop(); // Idempotent.
        QVERIFY(comp.pump());

        QCOMPARE(comp.stopCalls, 1);
        QCOMPARE(addedSpy.count(), 0); // Orphan handle arriving during stop is ignored and destroyed.
        QCOMPARE(comp.handlesCreated, 2);
        QCOMPARE(comp.handlesDestroyed, 1); // Orphan destroyed, while win-keep remains alive.
        QCOMPARE(comp.listsDestroyed, 1);
        QVERIFY(!list.isAvailable());
        QVERIFY(list.isFinished());
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(availSpy.at(0).at(0).toBool(), false);
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedChangedSpy.count(), 1);
        QCOMPARE(list.toplevels().size(), 1);
    }

    void globalRemovalCleansUpHandlesAndList()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendNewToplevel("win-a", "A", "org.example.A", true) != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(list.toplevels().size(), 1);

        QSignalSpy availSpy(&list, &ExtForeignToplevelList::availableChanged);
        QSignalSpy removedSpy(&list, &ExtForeignToplevelList::toplevelRemoved);

        comp.withdrawAllListGlobals();
        QVERIFY(comp.pump());

        QVERIFY(!list.isAvailable());
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(availSpy.at(0).at(0).toBool(), false);
        QCOMPARE(removedSpy.count(), 1);
        QVERIFY(list.toplevels().isEmpty());
        QCOMPARE(comp.handlesDestroyed, 1);
        QCOMPARE(comp.listsDestroyed, 1);
        QCOMPARE(comp.destroyOrder, QStringList({QStringLiteral("handle"), QStringLiteral("list")}));
    }

    void replacementGlobalHandoverOnRemoval()
    {
        FakeToplevelCompositor comp;
        wl_global* first = comp.advertiseListGlobal();
        wl_global* second = comp.advertiseListGlobal();

        ExtForeignToplevelList list(comp.clientDisplay, nullptr);
        QSignalSpy availSpy(&list, &ExtForeignToplevelList::availableChanged);
        QVERIFY(comp.pump());
        QVERIFY(list.isAvailable());
        QCOMPARE(comp.listsBound, 1);
        QCOMPARE(availSpy.count(), 1);

        // Removing the bound global binds the queued replacement cleanly.
        comp.withdrawListGlobal(first);
        QVERIFY(comp.pump());
        QVERIFY(list.isAvailable());
        QCOMPARE(comp.listsBound, 2);
        QCOMPARE(comp.listsDestroyed, 1);
        QCOMPARE(availSpy.count(), 1);

        // Removing the second global drops availability.
        comp.withdrawListGlobal(second);
        QVERIFY(comp.pump());
        QVERIFY(!list.isAvailable());
        QCOMPARE(comp.listsDestroyed, 2);
        QCOMPARE(availSpy.count(), 2);
        QCOMPARE(availSpy.at(1).at(0).toBool(), false);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void deleteListInsideToplevelRemovedDuringGlobalRemoval()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        auto list = std::make_unique<ExtForeignToplevelList>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(comp.sendNewToplevel("win-del", "Del", "org.example.Del", true) != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(list->toplevels().size(), 1);

        bool destroyedInSlot = false;
        connect(list.get(), &ExtForeignToplevelList::toplevelRemoved, list.get(), [&](ExtForeignToplevelHandle*) {
            destroyedInSlot = true;
            list.reset();
        });

        comp.withdrawAllListGlobals();
        QVERIFY(comp.pump());

        QVERIFY(destroyedInSlot);
        QCOMPARE(list.get(), nullptr);
        QCOMPARE(comp.handlesDestroyed, 1);
        QCOMPARE(comp.listsDestroyed, 1);
        QCOMPARE(comp.destroyOrder, QStringList({QStringLiteral("handle"), QStringLiteral("list")}));
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void deleteListInsideFinishedChangedOnRebindAfterStop()
    {
        FakeToplevelCompositor comp;
        wl_global* first = comp.advertiseListGlobal();

        auto list = std::make_unique<ExtForeignToplevelList>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        list->stop();
        QVERIFY(comp.pump());
        QVERIFY(list->isFinished());
        comp.withdrawListGlobal(first);
        QVERIFY(comp.pump());

        bool destroyedInFinishedChanged = false;
        connect(list.get(), &ExtForeignToplevelList::finishedChanged, list.get(), [&] {
            destroyedInFinishedChanged = true;
            list.reset();
        });

        comp.advertiseListGlobal();
        QVERIFY(comp.pump());

        QVERIFY(destroyedInFinishedChanged);
        QCOMPARE(list.get(), nullptr);
        QCOMPARE(comp.listsDestroyed, comp.listsBound);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void breakConnectionTeardownIsClean()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        auto list = std::make_unique<ExtForeignToplevelList>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(comp.sendNewToplevel("win-brk", "Broken", "org.example.Broken", true) != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(list->toplevels().size(), 1);

        comp.breakConnection();
        QVERIFY(!comp.pump());

        list.reset();
        QCOMPARE(list.get(), nullptr);
    }

    void destructorDestroysHandlesBeforeList()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        {
            ExtForeignToplevelList list(comp.clientDisplay, nullptr);
            QVERIFY(comp.pump());

            QVERIFY(comp.sendNewToplevel("win-1", "One", "org.example.One", true) != nullptr);
            QVERIFY(comp.sendNewToplevel("win-2", "Two", "org.example.Two", false) != nullptr); // Pending handle too.
            QVERIFY(comp.pump());
            QCOMPARE(comp.handlesCreated, 2);
        }

        QVERIFY(comp.pump());
        QCOMPARE(comp.handlesDestroyed, 2);
        QCOMPARE(comp.listsDestroyed, 1);
        QCOMPARE(comp.destroyOrder,
                 QStringList({QStringLiteral("handle"), QStringLiteral("handle"), QStringLiteral("list")}));
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void reentrantDestructionFromSignalSlotIsSafe()
    {
        FakeToplevelCompositor comp;
        comp.advertiseListGlobal();

        auto list = std::make_unique<ExtForeignToplevelList>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        bool destroyedInSlot = false;
        connect(list.get(), &ExtForeignToplevelList::toplevelAdded, list.get(), [&](ExtForeignToplevelHandle*) {
            destroyedInSlot = true;
            list.reset();
        });

        QVERIFY(comp.sendNewToplevel("win-boom", "Boom", "org.example.Boom", true) != nullptr);
        QVERIFY(comp.pump());

        QVERIFY(destroyedInSlot);
        QCOMPARE(list.get(), nullptr);
        QCOMPARE(comp.handlesDestroyed, 1);
        QCOMPARE(comp.listsDestroyed, 1);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }
};

QTEST_MAIN(TestExtForeignToplevelList)
#include "test_extforeigntoplevellist.moc"
