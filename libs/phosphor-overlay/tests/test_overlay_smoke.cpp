// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Behavioral coverage of the ShellHost public surface. Started life as
// the Phase-2 type-shape smoke test; now also pins the post-PR-#436
// contract fixes:
//   - hideSlot fires completion synchronously on every benign no-op
//     (no shell / no slot / null item / item not visible).
//   - destroyShell only fires PreDestroyCallback when a live surface is
//     being torn down (zeroed entries skip the callback so ~ShellHost
//     never re-enters partially-destroyed consumer state).
//   - rekey(k,k) returns true iff a live entry exists under k.
//   - rekey happy path migrates the entry across keys, preserving the
//     heap-allocated ShellState* so borrowed pointers stay valid.
//
// Most cases here need no live shellSurface and cover the lib-side
// state-machine paths that do not depend on one. The syncSurfaceState
// keyboard cases DO need a live surface, and get one from phosphor-layer's
// in-tree MockTransport rather than a real Wayland connection.

#include <PhosphorOverlay/PhosphorOverlay.h>

#include <PhosphorAnimation/PhosphorProfileRegistry.h>
#include <PhosphorAnimation/SurfaceAnimator.h>
#include <PhosphorLayer/Role.h>
#include <PhosphorLayer/Surface.h>
#include <PhosphorLayer/SurfaceConfig.h>
#include <PhosphorLayer/SurfaceFactory.h>
#include <PhosphorShellPatterns/Patterns.h>

#include "mocks/mockscreenprovider.h"
#include "mocks/mocktransport.h"
#include "mocks/testroles.h"

#include <QCoreApplication>
#include <QObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringLiteral>
#include <QtTest/QtTest>

#include <array>
#include <thread>

class TestOverlaySmoke : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void shellHostConstructsAndDestructs();
    void shellHostIsQObject();
    void stateForMaterializesOnFirstAccess();
    void stateForConstReturnsNullForUnknownScreen();
    void removeStateClearsEntry();
    void screenIdsReflectsLiveEntries();
    void failureFlagToggles();

    // rekey
    void rekeySameKeyReturnsFalseWhenNoLiveEntry();
    void rekeyReturnsFalseWhenDonorAbsent();
    void rekeyReturnsFalseWhenDonorHasNoLiveShell();

    // hideSlot completion-firing contract
    void hideSlotFiresCompletionWhenNoState();
    void hideSlotFiresCompletionWhenNoSlot();
    void hideSlotFiresCompletionWhenSlotItemIsNullQPointer();
    void hideSlotDropsCompletionOnEmptyArgs();
    void hideSlotDropsCompletionWhenAnimatorMissing();

    // destroyShell idempotency
    void destroyShellOnZeroedEntrySkipsCallback();
    void destroyShellOnAbsentEntryIsNoOp();

    // dtor cleanup
    void dtorWithMaterializedZeroedEntriesIsSafe();

    void makePerInstanceRoleAppendsScreenAndGenerationToScope();
    void registerConfigForRoleIsNoOpWithoutAnimator();

    // syncSurfaceState keyboard axis, over a mock-transport-backed surface
    void syncSurfaceStateDrivesKeyboardInteractivity();
    void liveRekeyPreservesPointerHandleAndFirstFrameWatch();
    void preDestroyCallbackMayRemoveStateSafely();
    void queuedStaleFrameSwappedAcrossRemapAndRebuildIsIgnored();
    void callbacksMayDeleteHostOrReenterSafely();
};

void TestOverlaySmoke::shellHostConstructsAndDestructs()
{
    PhosphorOverlay::ShellHost host;
    Q_UNUSED(host);
}

void TestOverlaySmoke::shellHostIsQObject()
{
    QObject parent;
    auto* host = new PhosphorOverlay::ShellHost(&parent);
    QCOMPARE(host->parent(), &parent);
}

void TestOverlaySmoke::stateForMaterializesOnFirstAccess()
{
    PhosphorOverlay::ShellHost host;
    QVERIFY(!host.hasState(QStringLiteral("DP-1")));

    auto& state = host.getOrCreateStateFor(QStringLiteral("DP-1"));
    Q_UNUSED(state);
    QVERIFY(host.hasState(QStringLiteral("DP-1")));
}

void TestOverlaySmoke::stateForConstReturnsNullForUnknownScreen()
{
    const PhosphorOverlay::ShellHost host;
    QCOMPARE(host.stateFor(QStringLiteral("never-seen")), static_cast<const PhosphorOverlay::ShellState*>(nullptr));
}

void TestOverlaySmoke::removeStateClearsEntry()
{
    PhosphorOverlay::ShellHost host;
    host.getOrCreateStateFor(QStringLiteral("DP-1"));
    QVERIFY(host.hasState(QStringLiteral("DP-1")));
    host.removeState(QStringLiteral("DP-1"));
    QVERIFY(!host.hasState(QStringLiteral("DP-1")));
}

void TestOverlaySmoke::screenIdsReflectsLiveEntries()
{
    PhosphorOverlay::ShellHost host;
    host.getOrCreateStateFor(QStringLiteral("DP-1"));
    host.getOrCreateStateFor(QStringLiteral("HDMI-A-1"));
    const auto ids = host.screenIds();
    QCOMPARE(ids.size(), 2);
    QVERIFY(ids.contains(QStringLiteral("DP-1")));
    QVERIFY(ids.contains(QStringLiteral("HDMI-A-1")));
}

void TestOverlaySmoke::failureFlagToggles()
{
    PhosphorOverlay::ShellHost host;
    QVERIFY(!host.hasFailure(QStringLiteral("DP-1")));
    host.markFailure(QStringLiteral("DP-1"));
    QVERIFY(host.hasFailure(QStringLiteral("DP-1")));
    host.clearFailure(QStringLiteral("DP-1"));
    QVERIFY(!host.hasFailure(QStringLiteral("DP-1")));
}

void TestOverlaySmoke::rekeySameKeyReturnsFalseWhenNoLiveEntry()
{
    PhosphorOverlay::ShellHost host;
    // No entry exists - postcondition "live entry at key" cannot hold.
    QCOMPARE(host.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-1")), false);
    // Materialize a zeroed entry - still no live shell.
    host.getOrCreateStateFor(QStringLiteral("DP-1"));
    QCOMPARE(host.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-1")), false);
}

void TestOverlaySmoke::rekeyReturnsFalseWhenDonorAbsent()
{
    PhosphorOverlay::ShellHost host;
    QCOMPARE(host.rekey(QStringLiteral("never-seen"), QStringLiteral("HDMI-A-1")), false);
}

void TestOverlaySmoke::rekeyReturnsFalseWhenDonorHasNoLiveShell()
{
    PhosphorOverlay::ShellHost host;
    // getOrCreateStateFor materializes a zeroed entry (shellSurface == nullptr).
    // Rekey requires a live shell on the donor and must reject this case
    // rather than silently moving an empty entry.
    host.getOrCreateStateFor(QStringLiteral("DP-1"));
    QCOMPARE(host.rekey(QStringLiteral("DP-1"), QStringLiteral("HDMI-A-1")), false);
}

void TestOverlaySmoke::hideSlotFiresCompletionWhenNoState()
{
    PhosphorOverlay::ShellHost host;
    PhosphorAnimation::PhosphorProfileRegistry registry;
    PhosphorAnimationLayer::SurfaceAnimator animator(registry);
    host.setSurfaceAnimator(&animator);

    int fired = 0;
    host.hideSlot(QStringLiteral("never-seen"), QStringLiteral("osd"), [&]() {
        ++fired;
    });
    QCOMPARE(fired, 1);
}

void TestOverlaySmoke::hideSlotFiresCompletionWhenNoSlot()
{
    PhosphorOverlay::ShellHost host;
    PhosphorAnimation::PhosphorProfileRegistry registry;
    PhosphorAnimationLayer::SurfaceAnimator animator(registry);
    host.setSurfaceAnimator(&animator);
    host.getOrCreateStateFor(QStringLiteral("DP-1")); // zeroed entry, no shellSurface

    int fired = 0;
    host.hideSlot(QStringLiteral("DP-1"), QStringLiteral("osd"), [&]() {
        ++fired;
    });
    QCOMPARE(fired, 1);
}

void TestOverlaySmoke::hideSlotFiresCompletionWhenSlotItemIsNullQPointer()
{
    // Pins the contract the daemon's PerScreenOverlayState slot
    // accessors (osdSlot / snapAssistSlot / ...) rely on: a slot
    // entry exists in the map but its QPointer<QQuickItem> is
    // already cleared (the underlying item was destroyed out from
    // under us, typically because the shell was torn down by a
    // deferred signal). hideSlot must fire completion synchronously
    // so consumer cleanup runs even on this race-window no-op path.
    PhosphorOverlay::ShellHost host;
    PhosphorAnimation::PhosphorProfileRegistry registry;
    PhosphorAnimationLayer::SurfaceAnimator animator(registry);
    host.setSurfaceAnimator(&animator);

    auto& state = host.getOrCreateStateFor(QStringLiteral("DP-1"));
    // Inject a SlotEntry whose QPointer is default-null. Mirrors the
    // "QML item never materialized" / "item already destroyed" cases.
    state.slots.insert(QStringLiteral("osd"),
                       PhosphorOverlay::SlotEntry{QPointer<QQuickItem>{}, PhosphorLayer::Role{}});

    int fired = 0;
    host.hideSlot(QStringLiteral("DP-1"), QStringLiteral("osd"), [&]() {
        ++fired;
    });
    // No shellSurface set on the state, so the "no shell" early-return
    // path fires the completion. This is also the correct behavior:
    // consumer cleanup must run regardless.
    QCOMPARE(fired, 1);
}

void TestOverlaySmoke::hideSlotDropsCompletionOnEmptyArgs()
{
    PhosphorOverlay::ShellHost host;
    PhosphorAnimation::PhosphorProfileRegistry registry;
    PhosphorAnimationLayer::SurfaceAnimator animator(registry);
    host.setSurfaceAnimator(&animator);

    int fired = 0;
    host.hideSlot(QString(), QStringLiteral("osd"), [&]() {
        ++fired;
    });
    host.hideSlot(QStringLiteral("DP-1"), QString(), [&]() {
        ++fired;
    });
    QCOMPARE(fired, 0);
}

void TestOverlaySmoke::hideSlotDropsCompletionWhenAnimatorMissing()
{
    PhosphorOverlay::ShellHost host;
    // No setSurfaceAnimator - programmer-setup error.

    int fired = 0;
    host.hideSlot(QStringLiteral("DP-1"), QStringLiteral("osd"), [&]() {
        ++fired;
    });
    QCOMPARE(fired, 0);
}

void TestOverlaySmoke::destroyShellOnZeroedEntrySkipsCallback()
{
    PhosphorOverlay::ShellHost host;
    host.getOrCreateStateFor(QStringLiteral("DP-1")); // zeroed (shellSurface == nullptr)

    int callbackFired = 0;
    host.setPreDestroyCallback([&](const QString&) {
        ++callbackFired;
    });
    host.destroyShell(QStringLiteral("DP-1"));
    QCOMPARE(callbackFired, 0);
}

void TestOverlaySmoke::destroyShellOnAbsentEntryIsNoOp()
{
    PhosphorOverlay::ShellHost host;
    int callbackFired = 0;
    host.setPreDestroyCallback([&](const QString&) {
        ++callbackFired;
    });
    host.destroyShell(QStringLiteral("never-seen"));
    QCOMPARE(callbackFired, 0);
}

void TestOverlaySmoke::dtorWithMaterializedZeroedEntriesIsSafe()
{
    int callbackFired = 0;
    {
        PhosphorOverlay::ShellHost host;
        host.setPreDestroyCallback([&](const QString&) {
            ++callbackFired;
        });
        // Materialize several zeroed entries via the public surface.
        host.getOrCreateStateFor(QStringLiteral("DP-1"));
        host.getOrCreateStateFor(QStringLiteral("HDMI-A-1"));
        host.getOrCreateStateFor(QStringLiteral("DP-2"));
    }
    // None had a live shellSurface, so PreDestroyCallback must not fire
    // during ~ShellHost - otherwise consumer state that may have
    // already started destruction would be re-entered.
    QCOMPARE(callbackFired, 0);
}

void TestOverlaySmoke::makePerInstanceRoleAppendsScreenAndGenerationToScope()
{
    const auto base = PhosphorShellPatterns::Hud().withScopePrefix(QStringLiteral("phosphor-overlay-test"));
    const auto perInstance = PhosphorOverlay::makePerInstanceRole(base, QStringLiteral("DP-1"), 7);
    QCOMPARE(perInstance.scopePrefix, QStringLiteral("phosphor-overlay-test-DP-1-7"));
    // The longest-prefix lookup the SurfaceAnimator does on per-instance
    // roles only resolves when the per-instance prefix starts with the
    // base prefix - pin that invariant.
    QVERIFY(perInstance.scopePrefix.startsWith(base.scopePrefix));
}

void TestOverlaySmoke::registerConfigForRoleIsNoOpWithoutAnimator()
{
    PhosphorOverlay::ShellHost host;
    // No setSurfaceAnimator call - the lib silently no-ops rather than
    // dereferencing a null animator pointer. Consumers that call this
    // without injection get nothing rather than a crash.
    const auto role = PhosphorShellPatterns::Hud().withScopePrefix(QStringLiteral("phosphor-overlay-test"));
    host.registerConfigForRole(role, {});
}

// The keyboard axis fails SILENTLY in production in both directions: a grab
// that never lands means the content simply never receives a keystroke, and
// one that never releases means the user's focused window stops receiving
// them. Neither raises an error or a log line, so nothing but a test notices.
//
// Two traps are load-bearing in how this is written:
//
//  - The factory MUST hand back a warmed surface. Surface::window() is null in
//    State::Constructed, and syncSurfaceState early-returns on a null window,
//    so a freshly-created surface would exercise nothing while every
//    assertion below still passed.
//  - MockTransportHandle::m_keyboard starts at None and attach() never seeds
//    it, so an "expect None" assertion passes vacuously against a ShellHost
//    whose keyboard block was deleted outright. Every None case here is
//    therefore preceded by a transition to Exclusive, and asserts the change.
void TestOverlaySmoke::syncSurfaceStateDrivesKeyboardInteractivity()
{
    using namespace PhosphorLayer;

    // Declared before the host so the host is destroyed first: ~ShellHost runs
    // destroyShell over every key, which touches the surface and its transport.
    Testing::MockTransport transport;
    Testing::MockScreenProvider screens;
    SurfaceFactory factory(Testing::makeDeps(&transport, &screens));

    PhosphorOverlay::ShellHost host;
    const QString screenId = QStringLiteral("screen-0");

    host.setSurfaceFactory([&](const QString&, QScreen* physScreen) -> Surface* {
        SurfaceConfig cfg;
        // Hud rather than Modal: it attaches kbd-None, matching the passive
        // shell role this axis exists to flip at runtime.
        cfg.role = Testing::makeHudRole();
        // Inline content settles the state machine synchronously in one drive
        // pass, so nothing here needs an event loop or a QTRY_.
        cfg.contentItem = std::make_unique<QQuickItem>();
        cfg.screen = physScreen;
        // The slot-shell configuration: no root animation, and the default
        // unmap-on-hide lifecycle, so the map edges below are real ones.
        cfg.animateRoot = false;
        cfg.debugName = QStringLiteral("kbd-axis");
        auto* surface = factory.create(std::move(cfg));
        // The attach is what gives the surface a window and a transport
        // handle, and syncSurfaceState needs both.
        surface->warmUp();
        return surface;
    });

    auto* state = host.ensureShell(screenId, screens.primary());
    QVERIFY(state != nullptr);
    // Guard the trap rather than trusting it: without these, every assertion
    // below would pass against a surface that never reached the write.
    QVERIFY(state->shellWindow() != nullptr);
    QVERIFY(state->shellSurface() != nullptr);
    auto* handle = state->shellSurface()->transport();
    QVERIFY(handle != nullptr);

    auto* window = state->shellWindow();

    // Visible and asking to type: the one combination that takes the keyboard.
    // This sync also maps the surface, so the grab waits for the first frame
    // (see syncSurfaceState): sent with the first buffer, KWin would decide
    // the activation under focus-stealing prevention.
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    QVERIFY(window->isVisible());
    QVERIFY(state->shellSurface()->isLogicallyShown());
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);
    Q_EMIT window->frameSwapped();
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::Exclusive);

    // The release edge the daemon depends on. The slot stays visible for its
    // whole fade-out, so the flag dropping - not the slot hiding - is what has
    // to hand the keyboard back.
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = false});
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    // Asking to type while nothing is visible must not hold the session's
    // keyboard on an unseen surface. The surface is already mapped here, so
    // the grab is immediate. The hide unmaps it: the idle shell is not left
    // on the output, which is what keeps fullscreen windows scanned out.
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::Exclusive);
    host.syncSurfaceState(screenId, {.visible = false, .inputGrabbing = false, .keyboardGrabbing = true});
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);
    QVERIFY(!window->isVisible());
    QVERIFY(!state->shellSurface()->isLogicallyShown());

    // A grab waiting for its first frame is dropped by a hide that lands
    // first, and the frame arriving later must not resurrect it.
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    QVERIFY(window->isVisible());
    host.syncSurfaceState(screenId, {.visible = false, .inputGrabbing = false, .keyboardGrabbing = true});
    Q_EMIT window->frameSwapped();
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    // Teardown hands the keyboard back before the surface goes, rather than
    // leaving the grab live until the event loop next turns. Remapped here,
    // so the grab lands on the first frame.
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    Q_EMIT window->frameSwapped();
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::Exclusive);
    host.destroyShell(screenId);
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);
}

void TestOverlaySmoke::liveRekeyPreservesPointerHandleAndFirstFrameWatch()
{
    using namespace PhosphorLayer;

    Testing::MockTransport transport;
    Testing::MockScreenProvider screens;
    SurfaceFactory factory(Testing::makeDeps(&transport, &screens));

    PhosphorOverlay::ShellHost host;
    host.setSurfaceFactory([&](const QString&, QScreen* physScreen) -> Surface* {
        SurfaceConfig cfg;
        cfg.role = Testing::makeHudRole();
        cfg.contentItem = std::make_unique<QQuickItem>();
        cfg.screen = physScreen;
        cfg.animateRoot = false;
        cfg.debugName = QStringLiteral("rekey-live");
        auto* surface = factory.create(std::move(cfg));
        surface->warmUp();
        return surface;
    });

    const QString oldKey = QStringLiteral("DP-1");
    const QString newKey = QStringLiteral("DP-1-renamed");
    auto* state = host.ensureShell(oldKey, screens.primary());
    QVERIFY(state != nullptr);
    const PhosphorOverlay::ShellHandle handle = host.handleFor(oldKey);
    QVERIFY(handle.isValid());

    host.syncSurfaceState(oldKey, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    // Rekey while awaiting first frame. Pointer, handle, and watch must survive.
    QVERIFY(host.rekey(oldKey, newKey));
    QCOMPARE(host.stateFor(newKey), state);
    QCOMPARE(host.handleFor(newKey), handle);
    QCOMPARE(host.stateForHandle(handle), state);
    QVERIFY(!host.hasState(oldKey));

    QVERIFY(state->shellWindow() != nullptr);
    Q_EMIT state->shellWindow()->frameSwapped();
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::Exclusive);
}

void TestOverlaySmoke::preDestroyCallbackMayRemoveStateSafely()
{
    using namespace PhosphorLayer;

    Testing::MockTransport transport;
    Testing::MockScreenProvider screens;
    SurfaceFactory factory(Testing::makeDeps(&transport, &screens));

    PhosphorOverlay::ShellHost host;
    host.setSurfaceFactory([&](const QString&, QScreen* physScreen) -> Surface* {
        SurfaceConfig cfg;
        cfg.role = Testing::makeHudRole();
        cfg.contentItem = std::make_unique<QQuickItem>();
        cfg.screen = physScreen;
        cfg.animateRoot = false;
        cfg.debugName = QStringLiteral("predestroy-remove");
        auto* surface = factory.create(std::move(cfg));
        surface->warmUp();
        return surface;
    });

    const QString screenId = QStringLiteral("DP-1");
    QVERIFY(host.ensureShell(screenId, screens.primary()) != nullptr);

    int callbackCalls = 0;
    bool rekeyDuringDestroy = true;
    host.setPreDestroyCallback([&](const QString& sid) {
        ++callbackCalls;
        if (callbackCalls == 1) {
            rekeyDuringDestroy = host.rekey(sid, QStringLiteral("DP-2"));
            host.syncSurfaceState(sid, {.visible = true, .inputGrabbing = true, .keyboardGrabbing = true});
            host.removeState(sid);
        }
    });

    host.destroyShell(screenId);
    QCOMPARE(callbackCalls, 1);
    QVERIFY(!rekeyDuringDestroy);
    QVERIFY(!host.hasState(screenId));
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);
}

void TestOverlaySmoke::queuedStaleFrameSwappedAcrossRemapAndRebuildIsIgnored()
{
    using namespace PhosphorLayer;

    Testing::MockTransport transport;
    Testing::MockScreenProvider screens;
    SurfaceFactory factory(Testing::makeDeps(&transport, &screens));

    PhosphorOverlay::ShellHost host;
    host.setSurfaceFactory([&](const QString&, QScreen* physScreen) -> Surface* {
        SurfaceConfig cfg;
        cfg.role = Testing::makeHudRole();
        cfg.contentItem = std::make_unique<QQuickItem>();
        cfg.screen = physScreen;
        cfg.animateRoot = false;
        cfg.debugName = QStringLiteral("stale-frame");
        auto* surface = factory.create(std::move(cfg));
        surface->warmUp();
        return surface;
    });

    const QString screenId = QStringLiteral("DP-1");
    auto* state = host.ensureShell(screenId, screens.primary());
    QVERIFY(state != nullptr);
    QVERIFY(state->shellWindow() != nullptr);
    QQuickWindow* window1 = state->shellWindow();

    // Case 1: queued render-thread frameSwapped arrives after hide + remap.
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = false});
    int staleQueuedDelivered = 0;
    const QMetaObject::Connection probe1 = QObject::connect(window1, &QQuickWindow::frameSwapped, &host, [&]() {
        ++staleQueuedDelivered;
    });
    std::thread([window1]() {
        Q_EMIT window1->frameSwapped();
    }).join();
    host.syncSurfaceState(screenId, {.visible = false, .inputGrabbing = false, .keyboardGrabbing = false});
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    // Deliver only queued MetaCall events on host so offscreen QPA does not
    // synthesize a real frame for the new map.
    QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
    QObject::disconnect(probe1);
    QCOMPARE(staleQueuedDelivered, 1);
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    // The fresh frame for the new map grants Exclusive.
    Q_EMIT window1->frameSwapped();
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::Exclusive);

    // Case 2: queued render-thread frameSwapped from a destroyed surface arrives after rebuild on the same handle.
    host.syncSurfaceState(screenId, {.visible = false, .inputGrabbing = false, .keyboardGrabbing = false});
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = false});
    staleQueuedDelivered = 0;
    const QMetaObject::Connection probe2 = QObject::connect(window1, &QQuickWindow::frameSwapped, &host, [&]() {
        ++staleQueuedDelivered;
    });
    std::thread([window1]() {
        Q_EMIT window1->frameSwapped();
    }).join();
    host.destroyShell(screenId);

    auto* rebuilt = host.ensureShell(screenId, screens.primary());
    QVERIFY(rebuilt != nullptr);
    QVERIFY(rebuilt->shellWindow() != nullptr);
    QQuickWindow* window2 = rebuilt->shellWindow();
    host.syncSurfaceState(screenId, {.visible = true, .inputGrabbing = false, .keyboardGrabbing = true});
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
    QObject::disconnect(probe2);
    QCOMPARE(staleQueuedDelivered, 1);
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::None);

    Q_EMIT window2->frameSwapped();
    QCOMPARE(transport.m_lastHandle->m_keyboard, KeyboardInteractivity::Exclusive);
    QCoreApplication::processEvents();
}

void TestOverlaySmoke::callbacksMayDeleteHostOrReenterSafely()
{
    using namespace PhosphorLayer;

    Testing::MockTransport transport;
    Testing::MockScreenProvider screens;
    SurfaceFactory factory(Testing::makeDeps(&transport, &screens));

    auto makeSurface = [&](QScreen* physScreen) -> Surface* {
        SurfaceConfig cfg;
        cfg.role = Testing::makeHudRole();
        cfg.contentItem = std::make_unique<QQuickItem>();
        cfg.screen = physScreen;
        cfg.animateRoot = false;
        cfg.debugName = QStringLiteral("reenter");
        auto* surface = factory.create(std::move(cfg));
        surface->warmUp();
        return surface;
    };

    const QString screenId = QStringLiteral("DP-1");

    // PostCreateCallback calling removeState causes ensureShell to return nullptr safely.
    {
        PhosphorOverlay::ShellHost host;
        host.setSurfaceFactory([&](const QString&, QScreen* physScreen) {
            return makeSurface(physScreen);
        });
        host.setPostCreateCallback([&](const QString& sid, PhosphorOverlay::ShellState&) {
            host.removeState(sid);
        });
        QCOMPARE(host.ensureShell(screenId, screens.primary()), nullptr);
        QVERIFY(!host.hasState(screenId));
    }

    // PreDestroyCallback replacing the surface via destroyShell + ensureShell keeps the replacement alive.
    {
        PhosphorOverlay::ShellHost host;
        host.setSurfaceFactory([&](const QString&, QScreen* physScreen) {
            return makeSurface(physScreen);
        });
        auto* initial = host.ensureShell(screenId, screens.primary());
        QVERIFY(initial != nullptr);
        Surface* firstSurface = initial->shellSurface();
        QVERIFY(firstSurface != nullptr);

        bool replaced = false;
        host.setPreDestroyCallback([&](const QString& sid) {
            if (!replaced) {
                replaced = true;
                host.destroyShell(sid);
                QVERIFY(host.ensureShell(sid, screens.primary()) != nullptr);
            }
        });

        host.removeState(screenId);
        QVERIFY(replaced);
        const auto* after = host.stateFor(screenId);
        QVERIFY(after != nullptr);
        QVERIFY(after->shellSurface() != nullptr);
        QVERIFY(after->shellSurface() != firstSurface);
    }

    // Deleting ShellHost inside SurfaceFactory, PostCreateCallback, and PreDestroyCallback stays memory-safe.
    // Capture a large payload by value so std::function allocates its state on the heap.
    const std::array<int, 16> sentinel{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    {
        auto host = std::make_unique<PhosphorOverlay::ShellHost>();
        host->setSurfaceFactory([&host, &makeSurface, sentinel](const QString&, QScreen* physScreen) -> Surface* {
            auto* s = makeSurface(physScreen);
            host.reset();
            return sentinel[15] == 16 ? s : nullptr;
        });
        QCOMPARE(host->ensureShell(screenId, screens.primary()), nullptr);
        QVERIFY(!host);
    }
    {
        auto host = std::make_unique<PhosphorOverlay::ShellHost>();
        host->setSurfaceFactory([&](const QString&, QScreen* physScreen) {
            return makeSurface(physScreen);
        });
        host->setPostCreateCallback([&host, sentinel](const QString&, PhosphorOverlay::ShellState&) {
            host.reset();
            QCOMPARE(sentinel[15], 16);
        });
        QCOMPARE(host->ensureShell(screenId, screens.primary()), nullptr);
        QVERIFY(!host);
    }
    {
        auto host = std::make_unique<PhosphorOverlay::ShellHost>();
        host->setSurfaceFactory([&](const QString&, QScreen* physScreen) {
            return makeSurface(physScreen);
        });
        QVERIFY(host->ensureShell(screenId, screens.primary()) != nullptr);
        host->setPreDestroyCallback([&host, sentinel](const QString&) {
            host.reset();
            QCOMPARE(sentinel[15], 16);
        });
        host->destroyShell(screenId);
        QVERIFY(!host);
    }

    QCoreApplication::processEvents();
}

QTEST_MAIN(TestOverlaySmoke)
#include "test_overlay_smoke.moc"
