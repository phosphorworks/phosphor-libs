// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorCompositor/PlacementTilingHandler.h>
#include <PhosphorCompositor/PlacementTilingPlan.h>
#include <PhosphorProtocol/ServiceConstants.h>

#include <QHash>
#include <QObject>
#include <QTest>
#include <QVector>

#include <algorithm>
#include <cstdint>

using namespace PhosphorCompositor;

namespace {

struct RecordedCall
{
    QString interface;
    QString method;
    QVariantList args;
    bool oneWay = false;
};

class MockTilingHost final : public IHost
{
public:
    QVector<WindowId> order;
    QHash<WindowId, WindowSnapshot> windows;
    QVector<OutputSnapshot> outputList;
    QHash<OutputId, QString> desktops;
    QString activity;
    WindowId active;
    bool showingDesktop = false;
    QVector<WindowId> activatedWindows;
    QVector<WindowId> raisedWindows;
    mutable int windowSnapshotCalls = 0;

    void addObserver(IHostObserver* /*observer*/) override
    {
    }

    void removeObserver(IHostObserver* /*observer*/) override
    {
    }

    bool isWindowAlive(WindowId id) const override
    {
        return windows.contains(id);
    }

    bool isOutputAlive(OutputId id) const override
    {
        return std::any_of(outputList.cbegin(), outputList.cend(), [id](const OutputSnapshot& o) {
            return o.id == id;
        });
    }

    std::optional<WindowSnapshot> windowSnapshot(WindowId id) const override
    {
        ++windowSnapshotCalls;
        const auto it = windows.constFind(id);
        if (it == windows.constEnd()) {
            return std::nullopt;
        }
        return it.value();
    }

    std::optional<OutputSnapshot> outputSnapshot(OutputId id) const override
    {
        for (const OutputSnapshot& o : outputList) {
            if (o.id == id) {
                return o;
            }
        }
        return std::nullopt;
    }

    QVector<WindowId> stackingOrder() const override
    {
        return order;
    }

    WindowId activeWindow() const override
    {
        return active;
    }

    QPointF cursorPosition() const override
    {
        return {};
    }

    QVector<OutputSnapshot> outputs() const override
    {
        return outputList;
    }

    OutputId outputAt(const QPointF& /*point*/) const override
    {
        return outputList.isEmpty() ? OutputId{} : outputList.first().id;
    }

    QString currentDesktop(OutputId outputId) const override
    {
        return desktops.value(outputId);
    }

    QString currentActivity() const override
    {
        return activity;
    }

    bool isShowingDesktop() const override
    {
        return showingDesktop;
    }

    void applyGeometry(WindowId /*id*/, const QRectF& /*geometry*/, GeometryApplyFlags /*flags*/) override
    {
    }

    void moveToOutput(WindowId /*id*/, OutputId /*outputId*/) override
    {
    }

    void moveToDesktop(WindowId /*id*/, const QString& /*desktopId*/) override
    {
    }

    void setMaximized(WindowId /*id*/, bool /*horizontal*/, bool /*vertical*/) override
    {
    }

    void setFullscreen(WindowId /*id*/, bool /*fullscreen*/) override
    {
    }

    void setKeepAbove(WindowId /*id*/, bool /*keepAbove*/) override
    {
    }

    void setKeepBelow(WindowId /*id*/, bool /*keepBelow*/) override
    {
    }

    void setNoBorder(WindowId /*id*/, bool /*noBorder*/) override
    {
    }

    void activateWindow(WindowId id) override
    {
        activatedWindows.append(id);
        active = id;
    }

    void raiseWindow(WindowId id) override
    {
        raisedWindows.append(id);
    }

    std::int64_t monotonicMs() const override
    {
        return 0;
    }

    TimerToken scheduleOutputTimer(OutputId /*outputId*/, int /*delayMs*/) override
    {
        return {};
    }

    void cancelOutputTimer(TimerToken /*token*/) override
    {
    }

    void requestRepaint(OutputId /*outputId*/) override
    {
    }
};

class MockTilingTransport final : public IPlacementTransport
{
public:
    QVector<RecordedCall> calls;

    void callAsync(QObject* /*context*/, const QString& interface, const QString& method, const QVariantList& args,
                   ReplyCallback /*onReply*/, int /*timeoutMs*/) override
    {
        calls.append({interface, method, args, false});
    }

    void callFireAndForget(QObject* /*context*/, const QString& interface, const QString& method,
                           const QVariantList& args, const QString& /*logContext*/) override
    {
        calls.append({interface, method, args, false});
    }

    void sendOneWay(const QString& interface, const QString& method, const QVariantList& args) override
    {
        calls.append({interface, method, args, true});
    }

    bool connectSignal(const QString& /*interface*/, const QString& /*signalName*/, QObject* /*receiver*/,
                       const char* /*slot*/) override
    {
        return true;
    }

    void disconnectSignal(const QString& /*interface*/, const QString& /*signalName*/, QObject* /*receiver*/,
                          const char* /*slot*/) override
    {
    }

    void loadSettingAsync(QObject* /*context*/, const QString& /*name*/,
                          std::function<void(const QVariant&)> /*onValue*/) override
    {
    }
};

WindowSnapshot makeWindow(std::uint32_t slot, const QString& stableId, const QString& appId, const QString& screenId,
                          OutputId outId, const QRectF& frame)
{
    WindowSnapshot snap;
    snap.id = WindowId::pack(slot, 1);
    snap.outputId = outId;
    snap.frameGeometry = frame;
    snap.pendingGeometry = frame;
    snap.role = WindowRoleFlags::Normal;
    snap.stableId = stableId;
    snap.appId = appId;
    snap.windowClass = appId;
    snap.caption = appId;
    snap.screenId = screenId;
    snap.desktops = {QStringLiteral("d1")};
    snap.activities = {QStringLiteral("a1")};
    return snap;
}

PhosphorProtocol::TileRequestEntry makeTileReq(const QString& windowId, const QString& screenId, const QRect& rect,
                                               bool floating = false)
{
    PhosphorProtocol::TileRequestEntry entry;
    entry.windowId = windowId;
    entry.screenId = screenId;
    entry.x = rect.x();
    entry.y = rect.y();
    entry.width = rect.width();
    entry.height = rect.height();
    entry.floating = floating;
    return entry;
}

} // namespace

class TestPlacementTilingHandler : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void managedAndScrollingScreensUseExactMembership()
    {
        MockTilingHost host;
        MockTilingTransport transport;
        PlacementTilingHandler handler(&host, &transport);

        handler.setManagedScreens({QString(), QStringLiteral("DP-1/vs:0"), QStringLiteral("HDMI-1")});
        handler.setScrollingScreens({QString(), QStringLiteral("HDMI-1"), QStringLiteral("eDP-1")});

        // Distinct virtual screens on the same physical output do not bleed across membership.
        QVERIFY(handler.isManagedScreen(QStringLiteral("DP-1/vs:0")));
        QVERIFY(!handler.isManagedScreen(QStringLiteral("DP-1")));
        QVERIFY(!handler.isManagedScreen(QStringLiteral("DP-1/vs:1")));
        QVERIFY(handler.isManagedScreen(QStringLiteral("HDMI-1")));
        QVERIFY(!handler.isManagedScreen(QStringLiteral("eDP-1")));
        QVERIFY(!handler.isManagedScreen(QString()));

        // Scrolling membership intersects managed screens.
        QVERIFY(handler.isScrollingScreen(QStringLiteral("HDMI-1")));
        QVERIFY(!handler.isScrollingScreen(QStringLiteral("eDP-1")));
        QVERIFY(!handler.isScrollingScreen(QStringLiteral("DP-1/vs:0")));

        // Dropping HDMI-1 from managedScreens immediately stops it reporting as scrolling.
        handler.setManagedScreens({QStringLiteral("DP-1/vs:0")});
        QVERIFY(!handler.isScrollingScreen(QStringLiteral("HDMI-1")));
    }

    void batchPlannerPartitionsTilesFloatsAndEnforcesGates()
    {
        MockTilingHost host;
        MockTilingTransport transport;
        const OutputId out1 = OutputId::pack(1, 1);

        auto wNormal = makeWindow(1, QStringLiteral("term|1"), QStringLiteral("term"), QStringLiteral("DP-1"), out1,
                                  QRectF(0, 0, 600, 600));
        auto wSuffixOnly = makeWindow(2, QStringLiteral("raw-2"), QStringLiteral("editor"), QStringLiteral("DP-1"),
                                      out1, QRectF(600, 0, 600, 600));
        auto wCompositeHost = makeWindow(9, QStringLiteral("notes|raw-9"), QStringLiteral("notes"),
                                         QStringLiteral("DP-1"), out1, QRectF(0, 0, 500, 500));
        auto wMinimized = makeWindow(3, QStringLiteral("min|3"), QStringLiteral("min"), QStringLiteral("DP-1"), out1,
                                     QRectF(0, 0, 500, 500));
        wMinimized.state |= WindowStateFlags::Minimized;
        auto wDragging = makeWindow(4, QStringLiteral("drag|4"), QStringLiteral("drag"), QStringLiteral("DP-1"), out1,
                                    QRectF(0, 0, 500, 500));
        wDragging.state |= WindowStateFlags::InteractiveMove;
        auto wFullscreen = makeWindow(5, QStringLiteral("fs|5"), QStringLiteral("fs"), QStringLiteral("DP-1"), out1,
                                      QRectF(0, 0, 1920, 1080));
        wFullscreen.state |= WindowStateFlags::Fullscreen;
        auto wWinFsAllowed = makeWindow(6, QStringLiteral("wfs|6"), QStringLiteral("wfs"), QStringLiteral("DP-1"), out1,
                                        QRectF(0, 0, 1920, 1080));
        wWinFsAllowed.state |= WindowStateFlags::Fullscreen;
        auto wWinFsHeld = makeWindow(7, QStringLiteral("raw-7"), QStringLiteral("wfsh"), QStringLiteral("DP-1"), out1,
                                     QRectF(0, 0, 1920, 1080));
        wWinFsHeld.state |= WindowStateFlags::Fullscreen;
        auto wFloat = makeWindow(8, QStringLiteral("flt|8"), QStringLiteral("flt"), QStringLiteral("DP-1"), out1,
                                 QRectF(100, 100, 400, 300));

        for (const auto& w : {wNormal, wSuffixOnly, wCompositeHost, wMinimized, wDragging, wFullscreen, wWinFsAllowed,
                              wWinFsHeld, wFloat}) {
            host.order.append(w.id);
            host.windows.insert(w.id, w);
        }

        PlacementTilingHandler handler(&host, &transport);
        // Fullscreen hold registered under live stableId blocks wire composite ID too.
        handler.setFullscreenHold(QStringLiteral("raw-7"), true);

        auto reqWinFsAllowed = makeTileReq(QStringLiteral("wfs|6"), QStringLiteral("DP-1"), QRect(0, 0, 960, 1080));
        reqWinFsAllowed.windowedFullscreen = true;
        reqWinFsAllowed.viewImmediate = true;

        auto reqWinFsHeld = makeTileReq(QStringLiteral("wfsh|raw-7"), QStringLiteral("DP-1"), QRect(960, 0, 960, 1080));
        reqWinFsHeld.windowedFullscreen = true;

        PhosphorProtocol::TileRequestList batch;
        batch.append(makeTileReq(QStringLiteral("term|1"), QStringLiteral("DP-1"), QRect(0, 0, 960, 1080)));
        batch.append(makeTileReq(QStringLiteral("editor|raw-2"), QStringLiteral("DP-1"), QRect(960, 0, 960, 1080)));
        batch.append(makeTileReq(QStringLiteral("raw-9"), QStringLiteral("DP-1"), QRect(0, 0, 480, 540)));
        batch.append(makeTileReq(QStringLiteral("min|3"), QStringLiteral("DP-1"), QRect(0, 0, 500, 500)));
        batch.append(makeTileReq(QStringLiteral("drag|4"), QStringLiteral("DP-1"), QRect(0, 0, 500, 500)));
        batch.append(makeTileReq(QStringLiteral("fs|5"), QStringLiteral("DP-1"), QRect(0, 0, 960, 1080)));
        batch.append(reqWinFsAllowed);
        batch.append(reqWinFsHeld);
        batch.append(
            makeTileReq(QStringLiteral("flt|8"), QStringLiteral("DP-1"), QRect(0, 0, 0, 0), /*floating=*/true));
        batch.append(makeTileReq(QStringLiteral("zero|9"), QStringLiteral("DP-1"), QRect(0, 0, 0, 0)));
        batch.append(makeTileReq(QStringLiteral("missing|10"), QStringLiteral("DP-1"), QRect(0, 0, 400, 400)));

        const TilingBatchPlan plan = handler.planTileBatch(batch);

        QCOMPARE(plan.tiles.size(), 4);
        QCOMPARE(plan.tiles.at(0).windowId, wNormal.id);
        QCOMPARE(plan.tiles.at(1).windowId, wSuffixOnly.id);
        QCOMPARE(plan.tiles.at(1).liveStableId, QStringLiteral("raw-2"));
        QCOMPARE(plan.tiles.at(2).windowId, wCompositeHost.id);
        QCOMPARE(plan.tiles.at(3).windowId, wWinFsAllowed.id);
        QCOMPARE(plan.floats.size(), 1);
        QCOMPARE(plan.floats.at(0).windowId, wFloat.id);
        QCOMPARE(plan.floats.at(0).canonicalId, QStringLiteral("flt|8"));
        QCOMPARE(plan.floats.at(0).liveStableId, QStringLiteral("flt|8"));
        QCOMPARE(plan.skippedMinimizedCount, 1);
        QCOMPARE(plan.skippedGestureCount, 1);
        QCOMPARE(plan.skippedFullscreenCount, 2);
        QCOMPARE(plan.skippedInvalidCount, 1);
        QCOMPARE(plan.skippedUnresolvedCount, 1);
        QVERIFY(plan.immediateViewScreens.contains(QStringLiteral("DP-1")));

        // Valid non-floating entries skipped for live-state apply remain in tiledByScreen.
        QVERIFY(plan.tiledByScreen.value(QStringLiteral("DP-1")).contains(QStringLiteral("drag|4")));
        QVERIFY(plan.tiledByScreen.value(QStringLiteral("DP-1")).contains(QStringLiteral("min|3")));
        QVERIFY(plan.tiledByScreen.value(QStringLiteral("DP-1")).contains(QStringLiteral("fs|5")));
    }

    void commitMembershipRespectsDesktopAndDragJurisdiction()
    {
        MockTilingHost host;
        MockTilingTransport transport;
        const OutputId out1 = OutputId::pack(1, 1);
        const OutputId out2 = OutputId::pack(2, 1);
        OutputSnapshot o1;
        o1.id = out1;
        o1.screenId = QStringLiteral("DP-1");
        OutputSnapshot o2;
        o2.id = out2;
        o2.screenId = QStringLiteral("HDMI-1");
        host.outputList = {o1, o2};
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.desktops.insert(out2, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        auto w1 = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1"), out1,
                             QRectF(0, 0, 500, 500));
        auto w2 = makeWindow(2, QStringLiteral("b|2"), QStringLiteral("b"), QStringLiteral("DP-1"), out1,
                             QRectF(500, 0, 500, 500));
        auto w3 = makeWindow(3, QStringLiteral("c|3"), QStringLiteral("c"), QStringLiteral("HDMI-1"), out2,
                             QRectF(1920, 0, 500, 500));
        auto wOtherDesk = makeWindow(4, QStringLiteral("other|4"), QStringLiteral("other"), QStringLiteral("HDMI-1"),
                                     out2, QRectF(1920, 0, 500, 500));
        wOtherDesk.desktops = {QStringLiteral("d2")};
        auto wDragged = makeWindow(5, QStringLiteral("drag|5"), QStringLiteral("drag"), QStringLiteral("HDMI-1"), out2,
                                   QRectF(1920, 0, 500, 500));
        wDragged.state |= WindowStateFlags::InteractiveMove;

        for (const auto& w : {w1, w2, w3, wOtherDesk, wDragged}) {
            host.order.append(w.id);
            host.windows.insert(w.id, w);
        }

        PlacementTilingHandler handler(&host, &transport);
        handler.markWindowTiled(QStringLiteral("HDMI-1"), QStringLiteral("other|4"));
        handler.markWindowTiled(QStringLiteral("HDMI-1"), QStringLiteral("drag|5"));

        PhosphorProtocol::TileRequestList batch1;
        batch1.append(makeTileReq(QStringLiteral("a|1"), QStringLiteral("DP-1"), QRect(0, 0, 500, 500)));
        batch1.append(makeTileReq(QStringLiteral("b|2"), QStringLiteral("DP-1"), QRect(500, 0, 500, 500)));
        const auto untiled1 = handler.commitPlannedMembership(handler.planTileBatch(batch1));
        QVERIFY(untiled1.isEmpty());
        QCOMPARE(handler.tiledScreenForWindow(QStringLiteral("a|1")), QStringLiteral("DP-1"));
        QCOMPARE(handler.tiledScreenForWindow(QStringLiteral("b|2")), QStringLiteral("DP-1"));

        // Batch 2 moves b|2 to HDMI-1, keeps a|1 on DP-1, and adds c|3 on HDMI-1.
        // Off-desktop other|4 and interactively dragged drag|5 must keep their tiled tracking.
        PhosphorProtocol::TileRequestList batch2;
        batch2.append(makeTileReq(QStringLiteral("a|1"), QStringLiteral("DP-1"), QRect(0, 0, 1000, 500)));
        batch2.append(makeTileReq(QStringLiteral("b|2"), QStringLiteral("HDMI-1"), QRect(1920, 0, 500, 500)));
        batch2.append(makeTileReq(QStringLiteral("c|3"), QStringLiteral("HDMI-1"), QRect(2420, 0, 500, 500)));
        const auto untiled2 = handler.commitPlannedMembership(handler.planTileBatch(batch2));
        QVERIFY(untiled2.isEmpty());
        QCOMPARE(handler.tiledScreenForWindow(QStringLiteral("b|2")), QStringLiteral("HDMI-1"));
        QVERIFY(handler.isWindowTiled(QStringLiteral("other|4")));
        QVERIFY(handler.isWindowTiled(QStringLiteral("drag|5")));
        QCOMPARE(handler.tiledWindowsOnScreen(QStringLiteral("DP-1")), QSet<QString>{QStringLiteral("a|1")});

        // Batch 3 omits in-view c|3 from HDMI-1 -> c|3 reported as untiled on HDMI-1.
        PhosphorProtocol::TileRequestList batch3;
        batch3.append(makeTileReq(QStringLiteral("b|2"), QStringLiteral("HDMI-1"), QRect(1920, 0, 1000, 500)));
        const auto untiled3 = handler.commitPlannedMembership(handler.planTileBatch(batch3));
        QCOMPARE(untiled3.value(QStringLiteral("HDMI-1")), QStringList{QStringLiteral("c|3")});
        QVERIFY(!handler.isWindowTiled(QStringLiteral("c|3")));

        // Engine-emitted windowsUntiledOnScreen removes only tracked windows.
        const QStringList removed = handler.applyUntiledWindows(
            QStringLiteral("DP-1"), {QStringLiteral("a|1"), QStringLiteral("never-tracked|99")});
        QCOMPARE(removed, QStringList{QStringLiteral("a|1")});
        QVERIFY(!handler.isWindowTiled(QStringLiteral("a|1")));
    }

    void notifyReleaseCloseAndCrossOutputTransfer()
    {
        MockTilingHost host;
        MockTilingTransport transport;
        PlacementTilingHandler handler(&host, &transport);
        handler.setManagedScreens({QStringLiteral("DP-1"), QStringLiteral("HDMI-1")});

        QVERIFY(!handler.notifyWindowOpened(QStringLiteral("a|1"), QStringLiteral("eDP-1"), QSize(200, 100), true));
        QVERIFY(transport.calls.isEmpty());

        QVERIFY(handler.notifyWindowOpened(QStringLiteral("a|1"), QStringLiteral("DP-1"), QSize(320, 240), true));
        QCOMPARE(transport.calls.size(), 1);
        QCOMPARE(transport.calls.last().interface, QString(PhosphorProtocol::Service::Interface::Tiling));
        QCOMPARE(transport.calls.last().method, QStringLiteral("windowOpened"));
        QCOMPARE(transport.calls.last().args.size(), 4);
        QCOMPARE(transport.calls.last().args.at(2).toInt(), 320);
        QCOMPARE(transport.calls.last().args.at(3).toInt(), 240);
        QCOMPARE(handler.notifiedScreenForWindow(QStringLiteral("a|1")), QStringLiteral("DP-1"));

        // Cross-output move between two managed screens releases old tracking and reannounces without focus.
        QVERIFY(handler.handleWindowScreenCrossing(QStringLiteral("a|1"), QStringLiteral("DP-1"),
                                                   QStringLiteral("HDMI-1"), QSize(320, 240), true));
        QCOMPARE(transport.calls.size(), 3);
        QCOMPARE(transport.calls.at(1).method, QStringLiteral("releaseWindowTracking"));
        QCOMPARE(transport.calls.at(2).method, QStringLiteral("windowReannounced"));
        QCOMPARE(transport.calls.at(2).args.size(), 4);
        QCOMPARE(transport.calls.at(2).args.at(1).toString(), QStringLiteral("HDMI-1"));
        QCOMPARE(handler.notifiedScreenForWindow(QStringLiteral("a|1")), QStringLiteral("HDMI-1"));

        // Moving onto an unmanaged screen releases managed tracking and does not reannounce.
        QVERIFY(!handler.handleWindowScreenCrossing(QStringLiteral("a|1"), QStringLiteral("HDMI-1"),
                                                    QStringLiteral("eDP-1"), QSize(320, 240), true));
        QCOMPARE(transport.calls.size(), 4);
        QCOMPARE(transport.calls.last().method, QStringLiteral("releaseWindowTracking"));
        QVERIFY(!handler.isWindowNotified(QStringLiteral("a|1")));

        // Closing a window on a managed screen clears stash and sends Tiling.windowClosed.
        QVERIFY(handler.notifyWindowOpened(QStringLiteral("b|2"), QStringLiteral("DP-1"), {}, false));
        handler.desktopMoveStash().stash(QStringLiteral("b|2"), QStringLiteral("DP-1"), QRectF(10, 20, 400, 300));
        handler.desktopMoveStash().setOwed(QStringLiteral("b|2"), true);
        handler.notifyWindowClosed(QStringLiteral("b|2"), QStringLiteral("DP-1"));
        QCOMPARE(transport.calls.last().method, QStringLiteral("windowClosed"));
        QVERIFY(!handler.isWindowNotified(QStringLiteral("b|2")));
        QVERIFY(!handler.desktopMoveStash().isOwed(QStringLiteral("b|2")));
        QVERIFY(!handler.desktopMoveStash()
                     .consumeForManagedArrival(QStringLiteral("b|2"), QStringLiteral("DP-1"))
                     .has_value());
    }

    void focusFollowsMouseAndFocusRequestHandleSuffixesAndShowDesktop()
    {
        MockTilingHost host;
        MockTilingTransport transport;
        const OutputId out1 = OutputId::pack(1, 1);
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        auto wLower = makeWindow(4, QStringLiteral("d|4"), QStringLiteral("d"), QStringLiteral("DP-1"), out1,
                                 QRectF(0, 0, 1000, 500));
        auto wTile1 = makeWindow(1, QStringLiteral("raw-1"), QStringLiteral("a"), QStringLiteral("DP-1"), out1,
                                 QRectF(0, 0, 500, 500));
        auto wTile2 = makeWindow(2, QStringLiteral("newApp|2"), QStringLiteral("b"), QStringLiteral("DP-1"), out1,
                                 QRectF(500, 0, 500, 500));
        auto wFloating = makeWindow(3, QStringLiteral("c|3"), QStringLiteral("c"), QStringLiteral("DP-1"), out1,
                                    QRectF(600, 100, 200, 200));
        auto wHidden = makeWindow(5, QStringLiteral("e|5"), QStringLiteral("e"), QStringLiteral("DP-1"), out1,
                                  QRectF(0, 0, 500, 500));
        wHidden.desktops = {QStringLiteral("d2")};

        host.order = {wLower.id, wTile1.id, wTile2.id, wFloating.id, wHidden.id};
        for (const auto& w : {wLower, wTile1, wTile2, wFloating, wHidden}) {
            host.windows.insert(w.id, w);
        }
        host.active = wTile1.id;

        PlacementTilingHandler handler(&host, &transport);
        handler.setManagedScreens({QStringLiteral("DP-1")});
        handler.setFocusFollowsMouse(true);
        // Mark tiled under composite / drifted wire IDs that differ from host stableId.
        handler.markWindowTiled(QStringLiteral("DP-1"), QStringLiteral("a|raw-1"));
        handler.markWindowTiled(QStringLiteral("DP-1"), QStringLiteral("oldApp|2"));

        // Occluding floating window prevents focus steal and does not snapshot lower windows.
        host.windowSnapshotCalls = 0;
        QCOMPARE(handler.handleCursorMoved(QPointF(650, 150), QStringLiteral("DP-1")), WindowId{});
        QCOMPARE(host.active, wTile1.id);
        QCOMPARE(host.windowSnapshotCalls, 3); // activeSnap + wHidden (filtered) + wFloating (occlusion stop)

        // Unobstructed tiled window activates lazily even with drifted appId prefix.
        host.windowSnapshotCalls = 0;
        QCOMPARE(handler.handleCursorMoved(QPointF(520, 20), QStringLiteral("DP-1")), wTile2.id);
        QCOMPARE(host.active, wTile2.id);

        // Engine focus request respects Show Desktop and resolves drifted prefixes.
        host.showingDesktop = true;
        QCOMPARE(handler.handleFocusWindowRequested(QStringLiteral("a|raw-1")), WindowId{});
        QVERIFY(host.raisedWindows.isEmpty());
        host.showingDesktop = false;

        QCOMPARE(handler.handleFocusWindowRequested(QStringLiteral("e|5")), WindowId{});
        QCOMPARE(handler.handleFocusWindowRequested(QStringLiteral("a|raw-1")), wTile1.id);
        QCOMPARE(host.raisedWindows.size(), 1);
        QCOMPARE(host.raisedWindows.at(0), wTile1.id);
        QCOMPARE(host.active, wTile1.id);
    }
};

QTEST_GUILESS_MAIN(TestPlacementTilingHandler)
#include "test_placement_tiling_handler.moc"
