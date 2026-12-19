// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The ext_background_effect_manager_v1 binding that BackgroundEffect owns,
// against an in-process libwayland server: the bind on the connection itself
// (no shell integration), the capabilities, and the global going away and
// coming back. ForeignRegistry stands in for Qt's registry, which feeds the
// binding in production (attachBackgroundEffect).

#include "backgroundeffect_internal.h"

#include "FakeWaylandServer.h"
#include "ext-background-effect-v1-server-protocol.h"

#include <QTest>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

using PhosphorWayland::BackgroundEffectBinding;

namespace {

class EffectServer : public FakeWaylandServer
{
public:
    ~EffectServer()
    {
        shutdown();
        withdraw();
    }

    /// Add a manager global. A compositor may advertise more than one.
    wl_global* advertise()
    {
        globals.push_back(
            wl_global_create(display, &ext_background_effect_manager_v1_interface, 1, this, &bindManager));
        return globals.back();
    }

    /// Remove one manager global.
    void withdraw(wl_global* global)
    {
        if (std::erase(globals, global) > 0) {
            wl_global_destroy(global);
        }
    }

    /// Remove every manager global.
    void withdraw()
    {
        for (wl_global* global : std::exchange(globals, {})) {
            wl_global_destroy(global);
        }
    }

    void sendCapabilities(uint32_t flags)
    {
        for (wl_resource* manager : managers) {
            ext_background_effect_manager_v1_send_capabilities(manager, flags);
        }
    }

    uint32_t capabilitiesOnBind = EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR;
    /// Send capabilitiesOnBind when a client binds. Else the test sends them.
    bool answerBind = true;
    std::vector<wl_resource*> managers;
    int bound = 0;
    int destroyed = 0;

private:
    static void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<EffectServer*>(data);
        auto* res =
            wl_resource_create(client, &ext_background_effect_manager_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_background_effect_manager_v1_interface kImpl = {
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
            .get_background_effect = nullptr,
        };
        wl_resource_set_implementation(res, &kImpl, self, [](wl_resource* resource) {
            auto* server = static_cast<EffectServer*>(wl_resource_get_user_data(resource));
            std::erase(server->managers, resource);
            ++server->destroyed;
        });
        self->managers.push_back(res);
        ++self->bound;
        if (self->answerBind) {
            ext_background_effect_manager_v1_send_capabilities(res, self->capabilitiesOnBind);
        }
    }

    std::vector<wl_global*> globals;
};

/// A registry of the test that passes its globals to an attached binding,
/// as Qt's registry does in production.
class ForeignRegistry
{
public:
    ForeignRegistry(wl_display* display, BackgroundEffectBinding& binding)
        : m_binding(binding)
        , m_registry(wl_display_get_registry(display))
    {
        static constexpr wl_registry_listener kListener = {
            .global =
                [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
                    PhosphorWayland::addBackgroundEffectGlobal(static_cast<ForeignRegistry*>(data)->m_binding, registry,
                                                               name, interface, version);
                },
            .global_remove =
                [](void* data, wl_registry*, uint32_t name) {
                    PhosphorWayland::removeBackgroundEffectGlobal(static_cast<ForeignRegistry*>(data)->m_binding, name);
                },
        };
        wl_registry_add_listener(m_registry, &kListener, this);
    }
    ~ForeignRegistry()
    {
        wl_registry_destroy(m_registry);
    }
    Q_DISABLE_COPY_MOVE(ForeignRegistry)

private:
    BackgroundEffectBinding& m_binding;
    wl_registry* m_registry;
};

struct ChangeCounter
{
    int count = 0;
    /// Whether blur was supported at each `changed` call.
    std::vector<bool> blur;
    BackgroundEffectBinding* binding = nullptr;

    void attach(BackgroundEffectBinding& target)
    {
        binding = &target;
        target.changed = [](void* data) {
            auto* self = static_cast<ChangeCounter*>(data);
            ++self->count;
            self->blur.push_back(PhosphorWayland::blurManager(*self->binding) != nullptr);
        };
        target.changedData = this;
    }
};

} // namespace

class TestBackgroundEffectBinding : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void nullDisplayStaysInert()
    {
        BackgroundEffectBinding binding;
        PhosphorWayland::attachBackgroundEffect(binding, nullptr);
        QVERIFY(!binding.registry);
        QVERIFY(!PhosphorWayland::blurManager(binding));
        PhosphorWayland::releaseBackgroundEffect(binding);
    }

    void bindsOnTheConnectionAndReadsTheCapabilities()
    {
        EffectServer server;
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);

        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry globals(server.clientDisplay, binding);
        QVERIFY(!PhosphorWayland::blurManager(binding));
        QVERIFY(server.pump());

        QCOMPARE(server.bound, 1);
        QVERIFY(binding.manager);
        QCOMPARE(binding.capabilities, uint32_t(EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR));
        QCOMPARE(PhosphorWayland::blurManager(binding), binding.manager);
        QCOMPARE(changes.count, 1);

        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(server.pump());
        QCOMPARE(server.destroyed, 1);
        QVERIFY(!binding.manager);
        QVERIFY(!binding.registry);
        QCOMPARE(changes.count, 1);
    }

    void noBlurWithoutTheCapability()
    {
        EffectServer server;
        server.capabilitiesOnBind = 0;
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry globals(server.clientDisplay, binding);
        QVERIFY(server.pump());
        QVERIFY(binding.manager);
        QVERIFY(!PhosphorWayland::blurManager(binding));

        server.sendCapabilities(EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);
        QVERIFY(server.pump());
        QVERIFY(PhosphorWayland::blurManager(binding));

        server.sendCapabilities(0);
        QVERIFY(server.pump());
        QVERIFY(!PhosphorWayland::blurManager(binding));
        QCOMPARE(changes.count, 3);
        PhosphorWayland::releaseBackgroundEffect(binding);
    }

    void unsupportedWithoutTheGlobal()
    {
        EffectServer server;
        BackgroundEffectBinding binding;
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry globals(server.clientDisplay, binding);
        QVERIFY(server.pump());
        QCOMPARE(binding.display, server.clientDisplay);
        QVERIFY(!binding.manager);
        QVERIFY(!PhosphorWayland::blurManager(binding));
        PhosphorWayland::releaseBackgroundEffect(binding);
    }

    void globalGoesAndComesBack()
    {
        EffectServer server;
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry globals(server.clientDisplay, binding);
        QVERIFY(server.pump());
        QVERIFY(PhosphorWayland::blurManager(binding));

        server.withdraw();
        QVERIFY(server.pump());
        QVERIFY(!binding.manager);
        QCOMPARE(binding.capabilities, 0u);
        QVERIFY(!PhosphorWayland::blurManager(binding));
        QCOMPARE(changes.count, 2);
        QCOMPARE(server.destroyed, 1);

        server.advertise();
        QVERIFY(server.pump());
        QCOMPARE(server.bound, 2);
        QVERIFY(PhosphorWayland::blurManager(binding));
        QCOMPARE(changes.count, 3);
        PhosphorWayland::releaseBackgroundEffect(binding);
    }

    // libwayland drops an event for a proxy that the client has destroyed, so
    // no handler of the released binding runs. Under ASan this pins that the
    // late event touches no freed memory.
    void capabilitiesAfterReleaseAreDropped()
    {
        EffectServer server;
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry globals(server.clientDisplay, binding);
        QVERIFY(server.pump());
        QCOMPARE(changes.count, 1);

        // The event is on the wire before the client destroys its objects.
        server.sendCapabilities(0);
        wl_display_flush_clients(server.display);
        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(server.pump());
        QCOMPARE(changes.count, 1);
        QCOMPARE(server.destroyed, 1);
    }

    void secondGlobalTakesOverWhenTheBoundOneGoes()
    {
        EffectServer server;
        wl_global* first = server.advertise();
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry globals(server.clientDisplay, binding);
        QVERIFY(server.pump());
        QCOMPARE(server.bound, 1);

        QCOMPARE(changes.count, 1);

        // The next manager takes over without a moment of no blur: `changed`
        // comes once, with the capabilities of the new manager.
        server.withdraw(first);
        QVERIFY(server.pump());
        QCOMPARE(server.bound, 2);
        QCOMPARE(server.destroyed, 1);
        QVERIFY(PhosphorWayland::blurManager(binding));
        QCOMPARE(changes.count, 2);
        QCOMPARE(changes.blur, (std::vector<bool>{true, true}));
        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(server.pump());
    }

    void capabilitiesArriveAfterTheBind()
    {
        EffectServer server;
        server.answerBind = false;
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry registry(server.clientDisplay, binding);
        QVERIFY(server.pump());

        // Bound, and nothing waits for the capabilities: support is not known
        // yet, and nothing is reported.
        QCOMPARE(server.bound, 1);
        QVERIFY(binding.manager);
        QVERIFY(binding.registry);
        QCOMPARE(PhosphorWayland::blurSupport(binding), PhosphorWayland::BlurSupport::Unknown);
        QVERIFY(!PhosphorWayland::blurManager(binding));
        QCOMPARE(changes.count, 0);

        server.sendCapabilities(EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);
        QVERIFY(server.pump());
        QCOMPARE(PhosphorWayland::blurSupport(binding), PhosphorWayland::BlurSupport::Supported);
        QCOMPARE(PhosphorWayland::blurManager(binding), binding.manager);
        QCOMPARE(changes.count, 1);

        // The registry belongs to its owner: a release leaves it alone.
        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(server.pump());
        QCOMPARE(server.destroyed, 1);
        QVERIFY(!binding.registry);
    }

    // While the capabilities of a replacement are on their way, support is
    // not known: the last report stands, so no `changed` comes until they
    // arrive, and then one with what they say.
    void takeoverWaitsForTheCapabilitiesOfTheReplacement()
    {
        EffectServer server;
        wl_global* first = server.advertise();
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry registry(server.clientDisplay, binding);
        QVERIFY(server.pump());
        QCOMPARE(changes.blur, (std::vector<bool>{true}));
        const uint64_t firstGeneration = binding.generation;

        server.answerBind = false;
        server.withdraw(first);
        QVERIFY(server.pump());
        QCOMPARE(server.bound, 2);
        QCOMPARE(PhosphorWayland::blurSupport(binding), PhosphorWayland::BlurSupport::Unknown);
        QVERIFY(binding.generation != firstGeneration);
        QCOMPARE(changes.count, 1);

        server.sendCapabilities(0);
        QVERIFY(server.pump());
        QCOMPARE(PhosphorWayland::blurSupport(binding), PhosphorWayland::BlurSupport::Unsupported);
        QCOMPARE(changes.blur, (std::vector<bool>{true, false}));
        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(server.pump());
    }

    // Qt removes every global of a broken connection when it reconnects. The
    // binding then leaves that connection with no request on it, and no
    // `changed`: the new connection reports.
    void aBrokenConnectionIsAbandoned()
    {
        EffectServer server;
        server.advertise();
        BackgroundEffectBinding binding;
        ChangeCounter changes;
        changes.attach(binding);
        PhosphorWayland::attachBackgroundEffect(binding, server.clientDisplay);
        ForeignRegistry registry(server.clientDisplay, binding);
        QVERIFY(server.pump());
        auto* const manager = binding.manager;
        QVERIFY(manager);
        const uint32_t name = binding.managerName;

        server.breakConnection();
        QVERIFY(!server.pump());
        PhosphorWayland::removeBackgroundEffectGlobal(binding, name);
        QVERIFY(!binding.display);
        QVERIFY(!binding.manager);
        QCOMPARE(PhosphorWayland::blurSupport(binding), PhosphorWayland::BlurSupport::Unsupported);
        QCOMPARE(changes.count, 1);
        // The abandoned proxy no longer points at the binding.
        QCOMPARE(wl_proxy_get_user_data(reinterpret_cast<wl_proxy*>(manager)), nullptr);
        // The connection is gone, so freeing the proxy sends nothing.
        wl_proxy_destroy(reinterpret_cast<wl_proxy*>(manager));
    }

    // The order of a reconnect: abandon the old connection, then take the
    // globals of the new one. The old connection gets no request.
    void abandonThenBindOnANewConnection()
    {
        EffectServer before;
        before.advertise();
        EffectServer after;
        after.advertise();
        BackgroundEffectBinding binding;
        PhosphorWayland::attachBackgroundEffect(binding, before.clientDisplay);
        auto oldRegistry = std::make_unique<ForeignRegistry>(before.clientDisplay, binding);
        QVERIFY(before.pump());
        auto* const oldManager = binding.manager;
        QVERIFY(PhosphorWayland::blurManager(binding));

        PhosphorWayland::abandonBackgroundEffect(binding);
        PhosphorWayland::attachBackgroundEffect(binding, after.clientDisplay);
        ForeignRegistry newRegistry(after.clientDisplay, binding);
        // The server side of the old connection only: its client is not
        // read again, as Qt never reads it again.
        wl_display_flush(before.clientDisplay);
        wl_event_loop_dispatch(wl_display_get_event_loop(before.display), 0);
        QCOMPARE(before.destroyed, 0);
        QVERIFY(after.pump());
        QCOMPARE(after.bound, 1);
        QVERIFY(PhosphorWayland::blurManager(binding));
        QCOMPARE(binding.display, after.clientDisplay);
        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(after.pump());
        QCOMPARE(after.destroyed, 1);
        wl_proxy_destroy(reinterpret_cast<wl_proxy*>(oldManager));
        oldRegistry.reset();
    }

    void movesToANewConnection()
    {
        EffectServer before;
        before.advertise();
        EffectServer after;
        after.advertise();
        BackgroundEffectBinding binding;
        PhosphorWayland::attachBackgroundEffect(binding, before.clientDisplay);
        ForeignRegistry beforeGlobals(before.clientDisplay, binding);
        QVERIFY(before.pump());
        QVERIFY(PhosphorWayland::blurManager(binding));

        // The caller replaces the connection, which is still connected: the
        // old one gets the destroy requests.
        PhosphorWayland::attachBackgroundEffect(binding, after.clientDisplay);
        ForeignRegistry afterGlobals(after.clientDisplay, binding);
        QVERIFY(!binding.manager);
        QVERIFY(before.pump());
        QCOMPARE(before.destroyed, 1);
        QCOMPARE(binding.display, after.clientDisplay);
        QVERIFY(after.pump());
        QCOMPARE(after.bound, 1);
        QVERIFY(PhosphorWayland::blurManager(binding));
        PhosphorWayland::releaseBackgroundEffect(binding);
        QVERIFY(after.pump());
        QCOMPARE(after.destroyed, 1);
    }
};

QTEST_GUILESS_MAIN(TestBackgroundEffectBinding)
#include "test_backgroundeffectbinding.moc"
