// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// IdleNotifier and LayerShellIntegration ext_idle_notifier_v1 v1/v2 binding
// against an in-process libwayland server over a socket pair.

#include <PhosphorWayland/IdleNotifier.h>

#include "FakeWaylandServer.h"
#include "ext-idle-notify-v1-server-protocol.h"
#include "qpa/layershellintegration.h"

#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <wayland-client.h>
#include <wayland-server.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using PhosphorWayland::IdleNotifier;
using PhosphorWayland::LayerShellIntegration;

namespace {

class IdleServer : public FakeWaylandServer
{
public:
    ~IdleServer()
    {
        shutdown();
        withdrawAll();
    }

    wl_global* advertiseNotifier(uint32_t version)
    {
        auto* global =
            wl_global_create(display, &ext_idle_notifier_v1_interface, static_cast<int>(version), this, &bindNotifier);
        notifierGlobals.push_back(global);
        return global;
    }

    void withdrawNotifier(wl_global* global)
    {
        if (std::erase(notifierGlobals, global) > 0) {
            wl_global_destroy(global);
        }
    }

    wl_global* advertiseSeat(uint32_t version = 5)
    {
        auto* global = wl_global_create(display, &wl_seat_interface, static_cast<int>(version), this, &bindSeat);
        seatGlobals.push_back(global);
        return global;
    }

    void withdrawSeat(wl_global* global)
    {
        if (std::erase(seatGlobals, global) > 0) {
            wl_global_destroy(global);
        }
    }

    void withdrawAll()
    {
        for (wl_global* g : std::exchange(notifierGlobals, {})) {
            wl_global_destroy(g);
        }
        for (wl_global* g : std::exchange(seatGlobals, {})) {
            wl_global_destroy(g);
        }
    }

    struct NotificationRecord
    {
        wl_resource* resource = nullptr;
        uint32_t timeout = 0;
        bool inputOnly = false;
        bool destroyed = false;
    };

    NotificationRecord* latestActiveNotification()
    {
        for (auto it = notifications.rbegin(); it != notifications.rend(); ++it) {
            if (!(*it)->destroyed) {
                return it->get();
            }
        }
        return nullptr;
    }

    int activeNotificationCount() const
    {
        int count = 0;
        for (const auto& rec : notifications) {
            if (!rec->destroyed) {
                ++count;
            }
        }
        return count;
    }

    std::vector<uint32_t> boundNotifierVersions;
    int notifierDestroyCount = 0;
    int seatBindCount = 0;
    int seatReleaseCount = 0;
    int idleNotificationRequests = 0;
    int inputIdleNotificationRequests = 0;
    std::vector<std::unique_ptr<NotificationRecord>> notifications;

private:
    static void bindNotifier(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<IdleServer*>(data);
        auto* res = wl_resource_create(wlClient, &ext_idle_notifier_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_idle_notifier_v1_interface kImpl = {
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
            .get_idle_notification =
                [](wl_client* c, wl_resource* resource, uint32_t notifId, uint32_t timeout, wl_resource* seat) {
                    auto* server = static_cast<IdleServer*>(wl_resource_get_user_data(resource));
                    server->createNotification(c, resource, notifId, timeout, seat, false);
                },
            .get_input_idle_notification =
                [](wl_client* c, wl_resource* resource, uint32_t notifId, uint32_t timeout, wl_resource* seat) {
                    auto* server = static_cast<IdleServer*>(wl_resource_get_user_data(resource));
                    server->createNotification(c, resource, notifId, timeout, seat, true);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, [](wl_resource* resource) {
            auto* server = static_cast<IdleServer*>(wl_resource_get_user_data(resource));
            ++server->notifierDestroyCount;
        });
        self->boundNotifierVersions.push_back(version);
    }

    void createNotification(wl_client* wlClient, wl_resource* notifierResource, uint32_t id, uint32_t timeout,
                            wl_resource* seat, bool inputOnly)
    {
        Q_UNUSED(seat)
        const int version = wl_resource_get_version(notifierResource);
        auto* res = wl_resource_create(wlClient, &ext_idle_notification_v1_interface, version, id);
        auto record = std::make_unique<NotificationRecord>();
        record->resource = res;
        record->timeout = timeout;
        record->inputOnly = inputOnly;
        NotificationRecord* recordPtr = record.get();
        notifications.push_back(std::move(record));
        if (inputOnly) {
            ++inputIdleNotificationRequests;
        } else {
            ++idleNotificationRequests;
        }
        static constexpr struct ext_idle_notification_v1_interface kNotifImpl = {
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(res, &kNotifImpl, recordPtr, [](wl_resource* resource) {
            auto* rec = static_cast<NotificationRecord*>(wl_resource_get_user_data(resource));
            rec->destroyed = true;
            rec->resource = nullptr;
        });
    }

    static void bindSeat(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<IdleServer*>(data);
        auto* res = wl_resource_create(wlClient, &wl_seat_interface, static_cast<int>(version), id);
        static constexpr struct wl_seat_interface kSeatImpl = {
            .get_pointer = nullptr,
            .get_keyboard = nullptr,
            .get_touch = nullptr,
            .release =
                [](wl_client*, wl_resource* resource) {
                    auto* server = static_cast<IdleServer*>(wl_resource_get_user_data(resource));
                    ++server->seatReleaseCount;
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(res, &kSeatImpl, self, nullptr);
        ++self->seatBindCount;
    }

    std::vector<wl_global*> notifierGlobals;
    std::vector<wl_global*> seatGlobals;
};

} // namespace

class TestIdleNotifier : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void inertWithoutDisplay()
    {
        IdleNotifier defaultNotifier;
        QCOMPARE(IdleNotifier::isSupported(), false);
        QCOMPARE(IdleNotifier::protocolVersion(), 0u);
        QCOMPARE(defaultNotifier.boundVersion(), 0u);
        QCOMPARE(defaultNotifier.isInputOnlySupported(), false);
        QCOMPARE(defaultNotifier.isInputOnly(), false);
        QCOMPARE(defaultNotifier.isArmed(), false);
        QCOMPARE(defaultNotifier.isIdle(), false);

        QSignalSpy inputOnlySpy(&defaultNotifier, &IdleNotifier::inputOnlyChanged);
        defaultNotifier.setInputOnly(false);
        QCOMPARE(inputOnlySpy.count(), 0);
        defaultNotifier.setInputOnly(true);
        QCOMPARE(defaultNotifier.isInputOnly(), true);
        QCOMPARE(inputOnlySpy.count(), 1);
        defaultNotifier.setInputOnly(true);
        QCOMPARE(inputOnlySpy.count(), 1);

        IdleNotifier nullDisplayNotifier(nullptr, nullptr);
        QCOMPARE(nullDisplayNotifier.boundVersion(), 0u);
        QCOMPARE(nullDisplayNotifier.isInputOnlySupported(), false);
        nullDisplayNotifier.setTimeout(5000ms);
        QCOMPARE(nullDisplayNotifier.isArmed(), false);
    }

    void v1FallbackUsesGetIdleNotification()
    {
        IdleServer server;
        server.advertiseSeat(1);
        server.advertiseNotifier(1);

        {
            IdleNotifier notifier(server.clientDisplay, nullptr);
            QVERIFY(server.pump());

            QCOMPARE(server.boundNotifierVersions.size(), std::size_t{1});
            QCOMPARE(server.boundNotifierVersions[0], 1u);
            QCOMPARE(notifier.boundVersion(), 1u);
            QCOMPARE(notifier.isInputOnlySupported(), false);

            QSignalSpy idleChangedSpy(&notifier, &IdleNotifier::idleChanged);
            QSignalSpy idledSpy(&notifier, &IdleNotifier::idled);
            QSignalSpy resumedSpy(&notifier, &IdleNotifier::resumed);

            notifier.setTimeout(5000ms);
            QVERIFY(server.pump());

            QVERIFY(notifier.isArmed());
            QCOMPARE(server.idleNotificationRequests, 1);
            QCOMPARE(server.inputIdleNotificationRequests, 0);
            auto* active = server.latestActiveNotification();
            QVERIFY(active != nullptr);
            QCOMPARE(active->timeout, 5000u);
            QCOMPARE(active->inputOnly, false);

            ext_idle_notification_v1_send_idled(active->resource);
            QVERIFY(server.pump());
            QCOMPARE(notifier.isIdle(), true);
            QCOMPARE(idledSpy.count(), 1);
            QCOMPARE(idleChangedSpy.count(), 1);

            ext_idle_notification_v1_send_resumed(active->resource);
            QVERIFY(server.pump());
            QCOMPARE(notifier.isIdle(), false);
            QCOMPARE(resumedSpy.count(), 1);
            QCOMPARE(idleChangedSpy.count(), 2);

            // Requesting inputOnly on a v1 compositor must fall back cleanly to v1
            // get_idle_notification instead of sending a v2 opcode.
            notifier.setInputOnly(true);
            QVERIFY(server.pump());

            QVERIFY(notifier.isInputOnly());
            QVERIFY(notifier.isArmed());
            QCOMPARE(server.idleNotificationRequests, 2);
            QCOMPARE(server.inputIdleNotificationRequests, 0);
            QVERIFY(active->destroyed);
            auto* fallback = server.latestActiveNotification();
            QVERIFY(fallback != nullptr);
            QCOMPARE(fallback->inputOnly, false);
            QCOMPARE(fallback->timeout, 5000u);

            ext_idle_notification_v1_send_idled(fallback->resource);
            QVERIFY(server.pump());
            QCOMPARE(notifier.isIdle(), true);
            QCOMPARE(idledSpy.count(), 2);
        }
        // v1 wl_seat uses wl_seat_destroy rather than wl_seat_release.
        QVERIFY(server.pump());
        QCOMPARE(server.seatReleaseCount, 0);
    }

    void v2UsesGetInputIdleNotificationWhenRequested()
    {
        IdleServer server;
        server.advertiseSeat(5);
        server.advertiseNotifier(2);

        IdleNotifier notifier(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        QCOMPARE(server.boundNotifierVersions.size(), std::size_t{1});
        QCOMPARE(server.boundNotifierVersions[0], 2u);
        QCOMPARE(notifier.boundVersion(), 2u);
        QCOMPARE(notifier.isInputOnlySupported(), true);

        // Default inputOnly == false preserves v1 get_idle_notification behavior.
        notifier.setTimeout(3000ms);
        QVERIFY(server.pump());

        QVERIFY(notifier.isArmed());
        QCOMPARE(server.idleNotificationRequests, 1);
        QCOMPARE(server.inputIdleNotificationRequests, 0);
        auto* firstNotif = server.latestActiveNotification();
        QVERIFY(firstNotif != nullptr);
        QCOMPARE(firstNotif->inputOnly, false);

        // Switching to inputOnly re-arms with v2 get_input_idle_notification.
        QSignalSpy inputOnlySpy(&notifier, &IdleNotifier::inputOnlyChanged);
        QSignalSpy idledSpy(&notifier, &IdleNotifier::idled);
        QSignalSpy resumedSpy(&notifier, &IdleNotifier::resumed);

        notifier.setInputOnly(true);
        QVERIFY(server.pump());

        QCOMPARE(inputOnlySpy.count(), 1);
        QVERIFY(notifier.isArmed());
        QVERIFY(firstNotif->destroyed);
        QCOMPARE(server.idleNotificationRequests, 1);
        QCOMPARE(server.inputIdleNotificationRequests, 1);

        auto* inputNotif = server.latestActiveNotification();
        QVERIFY(inputNotif != nullptr);
        QCOMPARE(inputNotif->inputOnly, true);
        QCOMPARE(inputNotif->timeout, 3000u);

        ext_idle_notification_v1_send_idled(inputNotif->resource);
        QVERIFY(server.pump());
        QCOMPARE(notifier.isIdle(), true);
        QCOMPARE(idledSpy.count(), 1);

        // Disarming while idle destroys the notification and emits implicit resume.
        notifier.setTimeout(0ms);
        QVERIFY(server.pump());
        QVERIFY(!notifier.isArmed());
        QVERIFY(!notifier.isIdle());
        QVERIFY(inputNotif->destroyed);
        QCOMPARE(resumedSpy.count(), 1);

        // Re-arming with inputOnly still true continues to use v2.
        notifier.setTimeout(1500ms);
        QVERIFY(server.pump());
        QCOMPARE(server.inputIdleNotificationRequests, 2);
        auto* secondInputNotif = server.latestActiveNotification();
        QVERIFY(secondInputNotif != nullptr);
        QCOMPARE(secondInputNotif->inputOnly, true);
        QCOMPARE(secondInputNotif->timeout, 1500u);

        // Switching back to inputOnly == false uses get_idle_notification again.
        notifier.setInputOnly(false);
        QVERIFY(server.pump());
        QCOMPARE(inputOnlySpy.count(), 2);
        QCOMPARE(server.idleNotificationRequests, 2);
        QCOMPARE(server.inputIdleNotificationRequests, 2);
        QVERIFY(secondInputNotif->destroyed);
    }

    void teardownDestroysServerResourcesAndGlobalRemovalDisarms()
    {
        IdleServer server;
        server.advertiseSeat(5);
        wl_global* global = server.advertiseNotifier(2);

        {
            IdleNotifier notifier(server.clientDisplay, nullptr);
            QVERIFY(server.pump());
            QCOMPARE(notifier.boundVersion(), 2u);

            QSignalSpy idleChangedSpy(&notifier, &IdleNotifier::idleChanged);
            QSignalSpy resumedSpy(&notifier, &IdleNotifier::resumed);

            notifier.setInputOnly(true);
            notifier.setTimeout(2000ms);
            QVERIFY(server.pump());
            QVERIFY(notifier.isArmed());

            auto* active = server.latestActiveNotification();
            QVERIFY(active != nullptr);
            ext_idle_notification_v1_send_idled(active->resource);
            QVERIFY(server.pump());
            QVERIFY(notifier.isIdle());
            QCOMPARE(idleChangedSpy.count(), 1);

            // Withdrawing the notifier global disarms immediately and emits implicit resume.
            server.withdrawNotifier(global);
            QVERIFY(server.pump());
            QVERIFY(!notifier.isArmed());
            QVERIFY(!notifier.isIdle());
            QCOMPARE(resumedSpy.count(), 1);
            QCOMPARE(idleChangedSpy.count(), 2);
            QCOMPARE(notifier.boundVersion(), 0u);
            QCOMPARE(notifier.isInputOnlySupported(), false);
            QCOMPARE(server.notifierDestroyCount, 1);
            QVERIFY(active->destroyed);
            QCOMPARE(server.activeNotificationCount(), 0);

            // Re-arming after global removal fails cleanly without crashing.
            notifier.setTimeout(4000ms);
            QVERIFY(server.pump());
            QVERIFY(!notifier.isArmed());
        }
        QVERIFY(server.pump());
        QCOMPARE(server.seatReleaseCount, 1);
    }

    void seatGlobalRemovalDisarmsAndResumes()
    {
        IdleServer server;
        wl_global* seatGlobal = server.advertiseSeat(5);
        server.advertiseNotifier(2);

        IdleNotifier notifier(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        QSignalSpy idleChangedSpy(&notifier, &IdleNotifier::idleChanged);
        QSignalSpy resumedSpy(&notifier, &IdleNotifier::resumed);

        notifier.setTimeout(2000ms);
        QVERIFY(server.pump());
        QVERIFY(notifier.isArmed());

        auto* active = server.latestActiveNotification();
        QVERIFY(active != nullptr);
        ext_idle_notification_v1_send_idled(active->resource);
        QVERIFY(server.pump());
        QVERIFY(notifier.isIdle());

        // Withdrawing the seat global disarms immediately and emits implicit resume.
        server.withdrawSeat(seatGlobal);
        QVERIFY(server.pump());
        QVERIFY(!notifier.isArmed());
        QVERIFY(!notifier.isIdle());
        QCOMPARE(resumedSpy.count(), 1);
        QCOMPARE(idleChangedSpy.count(), 2);
        QCOMPARE(server.seatReleaseCount, 1);
        QVERIFY(active->destroyed);
        QCOMPARE(server.activeNotificationCount(), 0);
    }

    void deleteInsideResumedSlotIsSafe()
    {
        IdleServer server;
        server.advertiseSeat(5);
        server.advertiseNotifier(2);

        auto notifier = std::make_unique<IdleNotifier>(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        notifier->setTimeout(2000ms);
        QVERIFY(server.pump());
        auto* active = server.latestActiveNotification();
        QVERIFY(active != nullptr);

        ext_idle_notification_v1_send_idled(active->resource);
        QVERIFY(server.pump());
        QVERIFY(notifier->isIdle());

        int resumedCalls = 0;
        QObject::connect(notifier.get(), &IdleNotifier::resumed, notifier.get(), [&] {
            ++resumedCalls;
            notifier.reset();
        });

        // Triggers destroyNotification() -> resumed() -> deletes notifier mid-createNotification().
        notifier->setTimeout(4000ms);
        QCOMPARE(resumedCalls, 1);
        QVERIFY(!notifier);
        QVERIFY(server.pump());
        QCOMPARE(server.activeNotificationCount(), 0);
        QCOMPARE(server.notifierDestroyCount, 1);
        QCOMPARE(server.seatReleaseCount, 1);
    }

    void destructorWhileIdleDoesNotEmitResumed()
    {
        IdleServer server;
        server.advertiseSeat(5);
        server.advertiseNotifier(2);

        int resumedCalls = 0;
        int idleChangedCalls = 0;
        {
            IdleNotifier notifier(server.clientDisplay, nullptr);
            QVERIFY(server.pump());

            notifier.setTimeout(2000ms);
            QVERIFY(server.pump());
            auto* active = server.latestActiveNotification();
            QVERIFY(active != nullptr);

            ext_idle_notification_v1_send_idled(active->resource);
            QVERIFY(server.pump());
            QVERIFY(notifier.isIdle());

            QObject::connect(&notifier, &IdleNotifier::resumed, &notifier, [&] {
                ++resumedCalls;
            });
            QObject::connect(&notifier, &IdleNotifier::idleChanged, &notifier, [&] {
                ++idleChangedCalls;
            });
        }
        QVERIFY(server.pump());
        QCOMPARE(resumedCalls, 0);
        QCOMPARE(idleChangedCalls, 0);
        QCOMPARE(server.activeNotificationCount(), 0);
    }

    void reentrantSetTimeoutAndSetInputOnlyInsideResumedDoesNotLeak()
    {
        IdleServer server;
        server.advertiseSeat(5);
        server.advertiseNotifier(2);

        IdleNotifier notifier(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        notifier.setTimeout(2000ms);
        QVERIFY(server.pump());
        auto* first = server.latestActiveNotification();
        QVERIFY(first != nullptr);

        ext_idle_notification_v1_send_idled(first->resource);
        QVERIFY(server.pump());
        QVERIFY(notifier.isIdle());

        QSignalSpy timeoutChangedSpy(&notifier, &IdleNotifier::timeoutChanged);
        QSignalSpy inputOnlyChangedSpy(&notifier, &IdleNotifier::inputOnlyChanged);

        bool reentered = false;
        QObject::connect(&notifier, &IdleNotifier::resumed, &notifier, [&] {
            if (reentered) {
                return;
            }
            reentered = true;
            notifier.setTimeout(9000ms);
            notifier.setInputOnly(true);
        });

        // Outer setTimeout triggers resumed() -> inner setTimeout(9000ms) + setInputOnly(true).
        // Outer createNotification() must bail out cleanly without leaking a proxy or duplicating signals.
        notifier.setTimeout(4000ms);
        QVERIFY(server.pump());

        QVERIFY(reentered);
        QCOMPARE(notifier.timeout(), 9000ms);
        QCOMPARE(notifier.isInputOnly(), true);
        QVERIFY(notifier.isArmed());
        QCOMPARE(timeoutChangedSpy.count(), 1);
        QCOMPARE(inputOnlyChangedSpy.count(), 1);
        QCOMPARE(server.activeNotificationCount(), 1);

        auto* active = server.latestActiveNotification();
        QVERIFY(active != nullptr);
        QCOMPARE(active->timeout, 9000u);
        QCOMPARE(active->inputOnly, true);

        // Also cover re-entrant setInputOnly() inside resumed() triggered by outer setInputOnly().
        ext_idle_notification_v1_send_idled(active->resource);
        QVERIFY(server.pump());
        QVERIFY(notifier.isIdle());

        bool reenteredInputOnly = false;
        QObject::connect(&notifier, &IdleNotifier::resumed, &notifier, [&] {
            if (reenteredInputOnly) {
                return;
            }
            reenteredInputOnly = true;
            notifier.setInputOnly(true);
        });

        notifier.setInputOnly(false);
        QVERIFY(server.pump());

        QVERIFY(reenteredInputOnly);
        QCOMPARE(notifier.isInputOnly(), true);
        QVERIFY(notifier.isArmed());
        // Only the inner setInputOnly(true) emits. The outer setInputOnly(false) must not duplicate it.
        QCOMPARE(inputOnlyChangedSpy.count(), 2);
        QCOMPARE(server.activeNotificationCount(), 1);
        auto* finalActive = server.latestActiveNotification();
        QVERIFY(finalActive != nullptr);
        QCOMPARE(finalActive->inputOnly, true);
    }

    void layerShellIntegrationBindsV1AndV2AndTracksRemoval()
    {
        IdleServer server;
        wl_global* v1Global = server.advertiseNotifier(1);

        std::unique_ptr<LayerShellIntegration> integration(LayerShellIntegration::create());
        wl_registry* registry = wl_display_get_registry(server.clientDisplay);
        auto registryGuard = qScopeGuard([&] {
            if (registry) {
                wl_proxy_set_user_data(reinterpret_cast<wl_proxy*>(registry), nullptr);
                wl_registry_destroy(registry);
                registry = nullptr;
            }
        });
        static constexpr wl_registry_listener kRegistryListener = {
            .global = LayerShellIntegration::registryHandler,
            .global_remove = LayerShellIntegration::registryRemoveHandler,
        };
        wl_registry_add_listener(registry, &kRegistryListener, integration.get());
        QVERIFY(server.pump());

        QVERIFY(integration->idleNotifier() != nullptr);
        QCOMPARE(integration->idleNotifierVersion(), 1u);
        QCOMPARE(server.boundNotifierVersions.size(), std::size_t{1});
        QCOMPARE(server.boundNotifierVersions[0], 1u);

        server.withdrawNotifier(v1Global);
        QVERIFY(server.pump());
        QCOMPARE(integration->idleNotifier(), nullptr);
        QCOMPARE(integration->idleNotifierVersion(), 0u);
        QCOMPARE(server.notifierDestroyCount, 1);

        // Re-advertise at v2: integration binds the new global cleanly at v2.
        server.advertiseNotifier(2);
        QVERIFY(server.pump());
        QVERIFY(integration->idleNotifier() != nullptr);
        QCOMPARE(integration->idleNotifierVersion(), 2u);
        QCOMPARE(server.boundNotifierVersions.size(), std::size_t{2});
        QCOMPARE(server.boundNotifierVersions[1], 2u);

        registryGuard.dismiss();
        wl_proxy_set_user_data(reinterpret_cast<wl_proxy*>(registry), nullptr);
        wl_registry_destroy(registry);
        registry = nullptr;
        integration.reset();
        QVERIFY(server.pump());
        QCOMPARE(server.notifierDestroyCount, 2);
    }
};

QTEST_GUILESS_MAIN(TestIdleNotifier)
#include "test_idlenotifier.moc"
