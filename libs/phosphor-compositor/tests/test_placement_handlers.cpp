// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/DecorationManager.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorCompositor/PlacementScreenChangeHandler.h>
#include <PhosphorCompositor/PlacementSnapAssistHandler.h>
#include <PhosphorCompositor/PlacementSnapHandler.h>
#include <PhosphorCompositor/SnapAssistFilter.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/WindowTypes.h>
#include <PhosphorProtocol/ZoneTypes.h>

#include <QCoreApplication>
#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QSignalSpy>
#include <QTest>
#include <QVector>

#include <tuple>

using namespace PhosphorCompositor;

namespace {

class MockHost final : public IHost
{
public:
    QVector<OutputSnapshot> outputList;
    QVector<WindowId> order;
    QHash<WindowId, WindowSnapshot> windows;
    WindowId active;
    QPointF cursor;
    QHash<OutputId, QString> desktops;
    QString activity;
    bool showingDesktop = false;
    std::int64_t nowMs = 1000;

    QVector<WindowId> activatedWindows;
    QVector<QPair<WindowId, bool>> noBorderCalls;
    QVector<QPair<WindowId, QRectF>> geometryCalls;

    std::uint64_t nextTimerVal = 1;
    QHash<TimerToken, OutputId> activeTimers;
    QVector<IHostObserver*> observers;

    void addObserver(IHostObserver* observer) override
    {
        if (observer && !observers.contains(observer)) {
            observers.append(observer);
        }
    }

    void removeObserver(IHostObserver* observer) override
    {
        observers.removeAll(observer);
    }

    bool isWindowAlive(WindowId id) const override
    {
        return windows.contains(id);
    }

    bool isOutputAlive(OutputId id) const override
    {
        for (const auto& o : outputList) {
            if (o.id == id) {
                return true;
            }
        }
        return false;
    }

    mutable int windowSnapshotCalls = 0;

    std::optional<WindowSnapshot> windowSnapshot(WindowId id) const override
    {
        ++windowSnapshotCalls;
        auto it = windows.constFind(id);
        if (it == windows.constEnd()) {
            return std::nullopt;
        }
        return it.value();
    }

    std::optional<OutputSnapshot> outputSnapshot(OutputId id) const override
    {
        for (const auto& o : outputList) {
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
        return cursor;
    }

    QVector<OutputSnapshot> outputs() const override
    {
        return outputList;
    }

    OutputId outputAt(const QPointF& point) const override
    {
        for (const auto& o : outputList) {
            if (o.geometry.contains(point)) {
                return o.id;
            }
        }
        return {};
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

    void applyGeometry(WindowId id, const QRectF& geometry, GeometryApplyFlags /*flags*/) override
    {
        geometryCalls.append({id, geometry});
        if (auto it = windows.find(id); it != windows.end()) {
            it->frameGeometry = geometry;
            it->pendingGeometry = geometry;
        }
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

    void setNoBorder(WindowId id, bool noBorder) override
    {
        noBorderCalls.append({id, noBorder});
        if (auto it = windows.find(id); it != windows.end()) {
            if (noBorder) {
                it->state |= WindowStateFlags::NoBorder;
            } else {
                it->state &= ~WindowStateFlags::NoBorder;
            }
        }
    }

    void activateWindow(WindowId id) override
    {
        activatedWindows.append(id);
        active = id;
    }

    void raiseWindow(WindowId /*id*/) override
    {
    }

    std::int64_t monotonicMs() const override
    {
        return nowMs;
    }

    TimerToken scheduleOutputTimer(OutputId outputId, int /*delayMs*/) override
    {
        if (!isOutputAlive(outputId)) {
            return {};
        }
        TimerToken tok{nextTimerVal++};
        activeTimers.insert(tok, outputId);
        return tok;
    }

    void cancelOutputTimer(TimerToken token) override
    {
        activeTimers.remove(token);
    }

    void requestRepaint(OutputId /*outputId*/) override
    {
    }

    void fireAllTimers()
    {
        const auto copy = activeTimers;
        activeTimers.clear();
        for (auto it = copy.constBegin(); it != copy.constEnd(); ++it) {
            const auto obsCopy = observers;
            for (IHostObserver* obs : obsCopy) {
                obs->onOutputTimerFired(it.value(), it.key());
            }
        }
    }
};

struct RecordedCall
{
    QString interface;
    QString method;
    QVariantList args;
    bool oneWay = false;
};

class MockTransport final : public IPlacementTransport
{
public:
    QVector<RecordedCall> calls;
    QHash<QString, TransportReply> repliesByMethod;

    void callAsync(QObject* context, const QString& interface, const QString& method, const QVariantList& args,
                   ReplyCallback onReply, int /*timeoutMs*/) override
    {
        calls.append({interface, method, args, false});
        TransportReply reply = repliesByMethod.value(method);
        QPointer<QObject> guard(context);
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [guard, hasCtx = (context != nullptr), onReply = std::move(onReply), reply = std::move(reply)]() {
                if (hasCtx && guard.isNull()) {
                    return;
                }
                if (onReply) {
                    onReply(reply);
                }
            },
            Qt::QueuedConnection);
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
        return;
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
    snap.state = WindowStateFlags::UserCanSetNoBorder;
    snap.stableId = stableId;
    snap.appId = appId;
    snap.windowClass = appId;
    snap.caption = appId;
    snap.screenId = screenId;
    snap.desktops = {QStringLiteral("d1")};
    snap.activities = {QStringLiteral("a1")};
    return snap;
}

class RecordingScreenObserver final : public IPlacementScreenChangeObserver
{
public:
    QVector<std::tuple<WindowId, QString, QString>> replayedCrossings;
    PhosphorProtocol::OutputSettleVerdictList receivedVerdicts;
    int finishedCount = 0;

    void onReplayCrossing(WindowId window, const QString& oldScreenId, const QString& newScreenId) override
    {
        replayedCrossings.append({window, oldScreenId, newScreenId});
    }

    void onSettleVerdicts(const PhosphorProtocol::OutputSettleVerdictList& verdicts,
                          const QHash<QString, QString>& /*sources*/) override
    {
        receivedVerdicts = verdicts;
    }

    void onScreenChangeFinished() override
    {
        ++finishedCount;
    }
};

/// A window on DP-1, which the test unplugs in the order of a compositor: the windows leave the output before the
/// change is told.
struct TwoOutputs
{
    MockHost host;
    MockTransport transport;
    RecordingScreenObserver observer;
    const OutputId out1 = OutputId::pack(1, 1);
    const OutputId out2 = OutputId::pack(2, 1);
    WindowId window;
    PlacementScreenChangeHandler handler{&host, &transport, &observer, 200};

    TwoOutputs()
    {
        const auto w = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1"), out1,
                                  QRectF(10, 20, 500, 500));
        window = w.id;
        host.order = {w.id};
        host.windows.insert(w.id, w);
        host.outputList = {output(out1, QStringLiteral("DP-1")), output(out2, QStringLiteral("HDMI-1"))};
        PhosphorProtocol::OutputSettleVerdict floats;
        floats.windowId = QStringLiteral("a|1");
        floats.verdict = PhosphorProtocol::OutputSettleVerdict::EvacueeFloat;
        floats.screenId = QStringLiteral("HDMI-1");
        transport.repliesByMethod.insert(
            QStringLiteral("reportOutputSettle"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::OutputSettleVerdictList{floats})}, {}, {}});
        host.addObserver(&handler);
    }
    ~TwoOutputs()
    {
        host.removeObserver(&handler);
    }
    static OutputSnapshot output(OutputId id, const QString& name)
    {
        OutputSnapshot o;
        o.id = id;
        o.screenId = name;
        o.name = name;
        return o;
    }
    void put(OutputId id, const QString& name)
    {
        host.windows[window].outputId = id;
        host.windows[window].screenId = name;
    }
    void maximizeVertically()
    {
        host.windows[window].state = host.windows[window].state | WindowStateFlags::MaximizedVertical;
        host.windows[window].frameGeometry = QRectF(0, 0, 500, 1080);
    }
    void unplug()
    {
        handler.captureEvacuees(out1, QStringLiteral("DP-1"));
        put(out2, QStringLiteral("HDMI-1"));
        host.outputList = {output(out2, QStringLiteral("HDMI-1"))};
        handler.onOutputsChanged();
    }
    void turnOffTheOnlyOne(OutputId id, const QString& name)
    {
        handler.captureEvacuees(id, name);
        put({}, {});
        host.outputList.clear();
        handler.onOutputsChanged();
    }
    bool settle()
    {
        host.fireAllTimers();
        QCoreApplication::processEvents();
        return !handler.isScreenChangeInProgress();
    }
    void plugIn()
    {
        host.outputList = {output(out1, QStringLiteral("DP-1")), output(out2, QStringLiteral("HDMI-1"))};
        handler.onOutputsChanged();
    }
};

} // namespace

class TestPlacementHandlers : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void snapAssistFilterUsesHostSnapshots()
    {
        MockHost host;
        const OutputId out1 = OutputId::pack(1, 1);
        const OutputId out2 = OutputId::pack(2, 1);
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.desktops.insert(out2, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        auto wExcluded = makeWindow(1, QStringLiteral("term|1"), QStringLiteral("term"), QStringLiteral("DP-1/vs:0"),
                                    out1, QRectF(0, 0, 500, 500));
        auto wSiblingVs = makeWindow(2, QStringLiteral("editor|2"), QStringLiteral("editor"),
                                     QStringLiteral("DP-1/vs:1"), out1, QRectF(100, 0, 500, 500));
        auto wOtherScreen = makeWindow(3, QStringLiteral("browser|3"), QStringLiteral("browser"),
                                       QStringLiteral("HDMI-1"), out2, QRectF(1920, 0, 500, 500));
        auto wMinimized = makeWindow(4, QStringLiteral("mail|4"), QStringLiteral("mail"), QStringLiteral("DP-1/vs:0"),
                                     out1, QRectF(0, 0, 400, 400));
        wMinimized.state |= WindowStateFlags::Minimized;

        for (const auto& w : {wExcluded, wSiblingVs, wOtherScreen, wMinimized}) {
            host.order.append(w.id);
            host.windows.insert(w.id, w);
        }

        const auto candidates = SnapAssistFilter::buildCandidates(
            &host, QStringLiteral("term|1"), QStringLiteral("DP-1/vs:0"), {QStringLiteral("term|1")});
        QCOMPARE(candidates.size(), 1);
        QCOMPARE(candidates.at(0).windowId, QStringLiteral("editor|2"));
    }

    void decorationManagerWorksOverIHost()
    {
        MockHost host;
        const OutputId out1 = OutputId::pack(1, 1);
        auto w1 = makeWindow(1, QStringLiteral("app|1"), QStringLiteral("app"), QStringLiteral("DP-1"), out1,
                             QRectF(10, 20, 800, 600));
        w1.pendingGeometry = QRectF(0, 0, 960, 1080);
        host.order.append(w1.id);
        host.windows.insert(w1.id, w1);

        DecorationManager mgr(host);
        QSignalSpy restoredSpy(&mgr, &DecorationManager::windowDecorationRestored);

        mgr.setRuleOverride(QStringLiteral("app|1"), true);
        QVERIFY(mgr.isBorderless(QStringLiteral("app|1")));
        QCOMPARE(host.noBorderCalls.size(), 1);
        QCOMPARE(host.noBorderCalls.at(0).second, true);
        QCOMPARE(host.geometryCalls.size(), 1);
        QCOMPARE(host.geometryCalls.at(0).second, QRectF(0, 0, 960, 1080));

        // Simulate external reset of noBorder -> resyncWindow re-hides it.
        host.windows[w1.id].state &= ~WindowStateFlags::NoBorder;
        mgr.resyncWindow(QStringLiteral("app|1"));
        QCOMPARE(host.noBorderCalls.size(), 2);
        QCOMPARE(host.noBorderCalls.at(1).second, true);

        // Rule force-show veto restores border and emits windowDecorationRestored.
        mgr.setRuleOverride(QStringLiteral("app|1"), false);
        QVERIFY(!mgr.isBorderless(QStringLiteral("app|1")));
        QCOMPARE(restoredSpy.count(), 1);
        QCOMPARE(host.noBorderCalls.last().second, false);
    }

    void placementSnapAssistHandlerFullChain()
    {
        MockHost host;
        MockTransport transport;
        const OutputId out1 = OutputId::pack(1, 1);
        OutputSnapshot outSnap;
        outSnap.id = out1;
        outSnap.screenId = QStringLiteral("DP-1");
        outSnap.scale = 2.0;
        host.outputList.append(outSnap);
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        auto wSnapped = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1"), out1,
                                   QRectF(0, 0, 500, 500));
        auto wCand = makeWindow(2, QStringLiteral("b|2"), QStringLiteral("b"), QStringLiteral("DP-1"), out1,
                                QRectF(500, 0, 500, 500));
        host.order = {wSnapped.id, wCand.id};
        host.windows.insert(wSnapped.id, wSnapped);
        host.windows.insert(wCand.id, wCand);

        PhosphorProtocol::EmptyZoneEntry ez;
        ez.zoneId = QStringLiteral("z2");
        ez.x = 500;
        ez.y = 0;
        ez.width = 500;
        ez.height = 500;
        transport.repliesByMethod.insert(
            QStringLiteral("getEmptyZones"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::EmptyZoneList{ez})}, {}, {}});
        PhosphorProtocol::SnapAssistCandidate engineCand;
        engineCand.windowId = QStringLiteral("b|2");
        engineCand.icon = QStringLiteral("b");
        engineCand.caption = QStringLiteral("b");
        transport.repliesByMethod.insert(
            QStringLiteral("getSnapAssistCandidates"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::SnapAssistCandidateList{engineCand})}, {}, {}});

        PlacementSnapAssistHandler handler(&host, &transport);
        handler.setEnabled(true);
        handler.setHandleResolver([](const WindowSnapshot& snap) {
            return QStringLiteral("handle-%1").arg(snap.id.slotIndex());
        });

        qreal observedScale = 0.0;
        QString observedHandle;
        handler.setBeforeShowHook([&](const QString&, const PhosphorProtocol::EmptyZoneList&,
                                      const PhosphorProtocol::SnapAssistCandidateList& cands, qreal scale) {
            observedScale = scale;
            if (!cands.isEmpty()) {
                observedHandle = cands.first().compositorHandle;
            }
        });

        handler.showContinuationIfNeeded(QStringLiteral("DP-1"), QStringLiteral("a|1"));
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();

        QCOMPARE(observedScale, 2.0);
        QCOMPARE(observedHandle, QStringLiteral("handle-2"));
        QCOMPARE(transport.calls.size(), 3);
        QCOMPARE(transport.calls.at(1).interface, QString(PhosphorProtocol::Service::Interface::WindowTracking));
        QCOMPARE(transport.calls.at(1).method, QStringLiteral("getSnapAssistCandidates"));
        QCOMPARE(transport.calls.at(1).args.size(), 3);
        QCOMPARE(transport.calls.at(1).args.at(0).toString(), QStringLiteral("DP-1"));
        QCOMPARE(transport.calls.at(1).args.at(1).toString(), QStringLiteral("a|1"));
        QCOMPARE(transport.calls.at(1).args.at(2).toString(), QStringLiteral("a|1"));
        QCOMPARE(transport.calls.at(2).method, QStringLiteral("showSnapAssist"));

        // Verify suffix lookup (raw host stableId matched by composite engine windowId),
        // m_windowFilter rejection, and fail-closed filtering of vanished windows.
        auto wRaw = makeWindow(3, QStringLiteral("raw-3"), QStringLiteral("c"), QStringLiteral("DP-1"), out1,
                               QRectF(0, 0, 400, 400));
        auto wRejected = makeWindow(4, QStringLiteral("d|4"), QStringLiteral("d"), QStringLiteral("DP-1"), out1,
                                    QRectF(0, 0, 400, 400));
        host.order.append(wRaw.id);
        host.order.append(wRejected.id);
        host.windows.insert(wRaw.id, wRaw);
        host.windows.insert(wRejected.id, wRejected);

        PhosphorProtocol::SnapAssistCandidate candRaw;
        candRaw.windowId = QStringLiteral("c|raw-3");
        PhosphorProtocol::SnapAssistCandidate candRejected;
        candRejected.windowId = QStringLiteral("d|4");
        PhosphorProtocol::SnapAssistCandidate candVanished;
        candVanished.windowId = QStringLiteral("gone|99");
        transport.repliesByMethod.insert(QStringLiteral("getSnapAssistCandidates"),
                                         TransportReply{true,
                                                        {QVariant::fromValue(PhosphorProtocol::SnapAssistCandidateList{
                                                            candRaw, candRejected, candVanished})},
                                                        {},
                                                        {}});

        handler.setWindowFilter([](const WindowSnapshot& snap) {
            return snap.appId != QLatin1String("d");
        });
        PhosphorProtocol::SnapAssistCandidateList shownCandidates;
        handler.setBeforeShowHook([&](const QString&, const PhosphorProtocol::EmptyZoneList&,
                                      const PhosphorProtocol::SnapAssistCandidateList& cands, qreal) {
            shownCandidates = cands;
        });

        handler.asyncShow(QStringLiteral("a|1"), QStringLiteral("DP-1"), {ez}, QStringLiteral("a|1"));
        QCoreApplication::processEvents();
        QCOMPARE(shownCandidates.size(), 1);
        QCOMPARE(shownCandidates.first().windowId, QStringLiteral("c|raw-3"));
        QCOMPARE(shownCandidates.first().compositorHandle, QStringLiteral("handle-3"));
    }

    void placementSnapHandlerFfmAndPreSnap()
    {
        MockHost host;
        MockTransport transport;
        const OutputId out1 = OutputId::pack(1, 1);
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        auto wLower = makeWindow(4, QStringLiteral("d|4"), QStringLiteral("d"), QStringLiteral("DP-1"), out1,
                                 QRectF(0, 0, 1000, 500));
        auto wSnapped1 = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1"), out1,
                                    QRectF(0, 0, 500, 500));
        auto wSnapped2 = makeWindow(2, QStringLiteral("b|2"), QStringLiteral("b"), QStringLiteral("DP-1"), out1,
                                    QRectF(500, 0, 500, 500));
        auto wFloatingPopup = makeWindow(3, QStringLiteral("c|3"), QStringLiteral("c"), QStringLiteral("DP-1"), out1,
                                         QRectF(600, 100, 200, 200));
        host.order = {wLower.id, wSnapped1.id, wSnapped2.id, wFloatingPopup.id};
        host.windows.insert(wLower.id, wLower);
        host.windows.insert(wSnapped1.id, wSnapped1);
        host.windows.insert(wSnapped2.id, wSnapped2);
        host.windows.insert(wFloatingPopup.id, wFloatingPopup);
        host.active = wSnapped1.id;

        QSet<QString> snapped{QStringLiteral("a|1"), QStringLiteral("b|2")};
        PlacementSnapHandler snap(&host, &transport);
        snap.setFocusFollowsMouse(true);
        snap.setSnappedWindowPredicate([&](const QString& id) {
            return snapped.contains(id);
        });

        // Cursor over floating popup occluding wSnapped2 must not steal focus
        // and must stop without snapshotting occluded windows below it.
        host.windowSnapshotCalls = 0;
        QCOMPARE(snap.handleCursorMoved(QPointF(650, 150), QStringLiteral("DP-1")), WindowId{});
        QCOMPARE(host.active, wSnapped1.id);
        QCOMPARE(host.windowSnapshotCalls, 2); // activeSnap + top wFloatingPopup only

        // Cursor over unobstructed area of wSnapped2 activates it without
        // snapshotting lower windows once wSnapped2 matches.
        host.windowSnapshotCalls = 0;
        QCOMPARE(snap.handleCursorMoved(QPointF(520, 20), QStringLiteral("DP-1")), wSnapped2.id);
        QCOMPARE(host.active, wSnapped2.id);
        QCOMPARE(host.windowSnapshotCalls, 3); // activeSnap + wFloatingPopup + wSnapped2

        // Moving inside the already-active top window reuses activeSnap.
        host.order = {wLower.id, wSnapped1.id, wFloatingPopup.id, wSnapped2.id};
        host.windowSnapshotCalls = 0;
        QCOMPARE(snap.handleCursorMoved(QPointF(520, 20), QStringLiteral("DP-1")), WindowId{});
        QCOMPARE(host.windowSnapshotCalls, 1); // activeSnap reused on top-of-stack hit

        // Pre-snap store sends WindowTracking.storePreTileGeometry.
        QVERIFY(snap.storePreSnapGeometry(wSnapped1.id, QRectF(10, 20, 300, 200), true));
        QCOMPARE(transport.calls.size(), 1);
        QCOMPARE(transport.calls.last().method, QStringLiteral("storePreTileGeometry"));

        snap.cancelSnap();
        QCOMPARE(transport.calls.size(), 2);
        QCOMPARE(transport.calls.last().method, QStringLiteral("cancelSnap"));
        QVERIFY(transport.calls.last().oneWay);
    }

    void placementScreenChangeHandlerDebounceEvacueesAndSettle()
    {
        MockHost host;
        MockTransport transport;
        RecordingScreenObserver obs;

        const OutputId out1 = OutputId::pack(1, 1);
        const OutputId out2 = OutputId::pack(2, 1);
        OutputSnapshot o1;
        o1.id = out1;
        o1.screenId = QStringLiteral("DP-1");
        o1.name = QStringLiteral("DP-1");
        OutputSnapshot o2;
        o2.id = out2;
        o2.screenId = QStringLiteral("HDMI-1");
        o2.name = QStringLiteral("HDMI-1");
        host.outputList = {o1, o2};
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.desktops.insert(out2, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        auto w1 = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1"), out1,
                             QRectF(0, 0, 500, 500));
        host.order = {w1.id};
        host.windows.insert(w1.id, w1);

        PlacementScreenChangeHandler handler(&host, &transport, &obs, 200);
        host.addObserver(&handler);

        // Capture evacuees before DP-1 disappears, then start a screen change.
        handler.captureEvacuees(out1, QStringLiteral("DP-1"));
        QVERIFY(handler.holdsUnclassifiedRecord(w1.id));

        handler.onOutputsChanged();
        QVERIFY(handler.isScreenChangeInProgress());

        // Move window onto HDMI-1 and defer its crossing.
        host.windows[w1.id].outputId = out2;
        host.windows[w1.id].screenId = QStringLiteral("HDMI-1");
        handler.deferCrossing(w1.id, QStringLiteral("DP-1"));
        QVERIFY(handler.crossingAwaitsSettle(w1.id));

        // Configure reportOutputSettle reply: UserMove -> replays crossing.
        PhosphorProtocol::OutputSettleVerdict v;
        v.windowId = QStringLiteral("a|1");
        v.verdict = PhosphorProtocol::OutputSettleVerdict::UserMove;
        v.screenId = QStringLiteral("HDMI-1");
        transport.repliesByMethod.insert(
            QStringLiteral("reportOutputSettle"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::OutputSettleVerdictList{v})}, {}, {}});

        host.fireAllTimers();
        QCoreApplication::processEvents();

        QVERIFY(!handler.isScreenChangeInProgress());
        QCOMPARE(obs.receivedVerdicts.size(), 1);
        QCOMPARE(obs.replayedCrossings.size(), 1);
        QCOMPARE(std::get<1>(obs.replayedCrossings.first()), QStringLiteral("DP-1"));
        QCOMPARE(std::get<2>(obs.replayedCrossings.first()), QStringLiteral("HDMI-1"));
        QCOMPARE(obs.finishedCount, 1);

        // Crossing reporting delegates routing to WindowTracking.reportWindowScreenCrossing.
        handler.reportCrossing(w1.id, QStringLiteral("DP-1"), QStringLiteral("HDMI-1"));
        QCOMPARE(transport.calls.size(), 2);
        QCOMPARE(transport.calls.last().method, QStringLiteral("reportWindowScreenCrossing"));
        QCOMPARE(transport.calls.last().args.size(), 3);
        QCOMPARE(transport.calls.last().args.at(0).toString(), QStringLiteral("a|1"));
        QCOMPARE(transport.calls.last().args.at(1).toString(), QStringLiteral("DP-1"));
        QCOMPARE(transport.calls.last().args.at(2).toString(), QStringLiteral("HDMI-1"));

        host.removeObserver(&handler);
    }

    /// A window opened while no output was on. The first output that comes takes it, so it left no other one.
    void aWindowThatWasOnNoOutputIsNoEvacuee()
    {
        MockHost host;
        MockTransport transport;
        RecordingScreenObserver obs;

        const OutputId out1 = OutputId::pack(1, 1);
        OutputSnapshot o1;
        o1.id = out1;
        o1.screenId = QStringLiteral("DP-1");
        o1.name = QStringLiteral("DP-1");
        host.outputList = {o1};

        const QRectF frame(0, 0, 500, 500);
        const auto homeless = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QString(), OutputId{}, frame);
        const auto moved =
            makeWindow(2, QStringLiteral("a|2"), QStringLiteral("a"), QStringLiteral("HDMI-1"), OutputId{}, frame);
        host.order = {homeless.id, moved.id};
        host.windows.insert(homeless.id, homeless);
        host.windows.insert(moved.id, moved);

        PlacementScreenChangeHandler handler(&host, &transport, &obs, 200);
        handler.onOutputsChanged();
        QVERIFY(handler.isScreenChangeInProgress());
        for (const WindowId id : {homeless.id, moved.id}) {
            host.windows[id].outputId = out1;
            host.windows[id].screenId = QStringLiteral("DP-1");
        }

        const auto rows = handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().windowId, QStringLiteral("a|2"));
        QCOMPARE(rows.first().sourceScreenId, QStringLiteral("HDMI-1"));
        QCOMPARE(rows.first().sourceConnected, false);
    }

    /// The only output goes away, and it or another one comes back. The window had no output in between, so its record
    /// tells which one it left.
    void aWindowWithoutAnOutputInBetweenLeftTheOneOfItsRecord_data()
    {
        QTest::addColumn<QString>("next");
        QTest::addColumn<bool>("isConnected");
        QTest::newRow("the same output") << QStringLiteral("DP-1") << true;
        QTest::newRow("another output") << QStringLiteral("HDMI-1") << false;
    }
    void aWindowWithoutAnOutputInBetweenLeftTheOneOfItsRecord()
    {
        QFETCH(const QString, next);
        QFETCH(const bool, isConnected);
        MockHost host;
        MockTransport transport;
        RecordingScreenObserver obs;

        const OutputId before = OutputId::pack(1, 1);
        const OutputId after = OutputId::pack(2, 1);
        const auto window = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1"), before,
                                       QRectF(0, 0, 500, 500));
        host.order = {window.id};
        host.windows.insert(window.id, window);
        PlacementScreenChangeHandler handler(&host, &transport, &obs, 200);
        handler.captureEvacuees(before, QStringLiteral("DP-1"));

        host.windows[window.id].outputId = OutputId{};
        host.windows[window.id].screenId.clear();
        OutputSnapshot output;
        output.id = after;
        output.screenId = next;
        output.name = next;
        host.outputList = {output};
        handler.onOutputsChanged();
        host.windows[window.id].outputId = after;
        host.windows[window.id].screenId = next;
        host.windows[window.id].frameGeometry = QRectF(100, 50, 400, 300);
        host.windows[window.id].pendingGeometry = QRectF(100, 50, 400, 300);

        const auto rows = handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().sourceScreenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.first().sourceConnected, isConnected);
        QCOMPARE(QRect(rows.first().baseX, rows.first().baseY, rows.first().baseWidth, rows.first().baseHeight),
                 QRect(100, 50, 400, 300));
    }

    void screenChangeHandlerStopVirtualScreensAndSecondUnplugCycle()
    {
        MockHost host;
        MockTransport transport;
        RecordingScreenObserver obs;

        const OutputId out1 = OutputId::pack(1, 1);
        const OutputId out2 = OutputId::pack(2, 1);
        OutputSnapshot o1;
        o1.id = out1;
        o1.screenId = QStringLiteral("DP-1");
        o1.name = QStringLiteral("DP-1");
        OutputSnapshot o2;
        o2.id = out2;
        o2.screenId = QStringLiteral("HDMI-1");
        o2.name = QStringLiteral("HDMI-1");
        host.outputList = {o1, o2};
        host.desktops.insert(out1, QStringLiteral("d1"));
        host.desktops.insert(out2, QStringLiteral("d1"));
        host.activity = QStringLiteral("a1");

        // Window carries virtual screen ID while output carries physical ID.
        auto w1 = makeWindow(1, QStringLiteral("a|1"), QStringLiteral("a"), QStringLiteral("DP-1/vs:0"), out1,
                             QRectF(10, 20, 500, 500));
        host.order = {w1.id};
        host.windows.insert(w1.id, w1);

        PlacementScreenChangeHandler handler(&host, &transport, &obs, 200);
        host.addObserver(&handler);

        // Unplug #1: capture evacuees, start settle, then stop() before reply arrives.
        handler.captureEvacuees(out1, QStringLiteral("DP-1"));
        QVERIFY(handler.holdsUnclassifiedRecord(w1.id));

        handler.onOutputsChanged();
        handler.onWindowMoveResizeStarted(w1.id, false, MoveResizeEdge::None);
        host.windows[w1.id].outputId = out2;
        host.windows[w1.id].screenId = QStringLiteral("HDMI-1/vs:0");
        handler.deferCrossing(w1.id, QStringLiteral("DP-1/vs:0"));

        const auto rowsBeforeStop = handler.buildSettleRows();
        QCOMPARE(rowsBeforeStop.size(), 1);
        QCOMPARE(rowsBeforeStop.first().sourceConnected, true);
        QCOMPARE(rowsBeforeStop.first().kwinOnly, false);

        PhosphorProtocol::OutputSettleVerdict readopt;
        readopt.windowId = QStringLiteral("a|1");
        readopt.verdict = PhosphorProtocol::OutputSettleVerdict::Readopt;
        readopt.screenId = QStringLiteral("DP-1");
        transport.repliesByMethod.insert(
            QStringLiteral("reportOutputSettle"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::OutputSettleVerdictList{readopt})}, {}, {}});

        host.fireAllTimers();
        // stop() before queued reply runs must discard the stale reply completely.
        handler.stop();
        QCoreApplication::processEvents();
        QVERIFY(!handler.isScreenChangeInProgress());
        QVERIFY(obs.receivedVerdicts.isEmpty());
        QCOMPARE(obs.finishedCount, 0);

        // Now complete replug #1 with Readopt verdict -> connected evacuee record is pruned.
        host.windows[w1.id].outputId = out1;
        host.windows[w1.id].screenId = QStringLiteral("DP-1/vs:0");
        handler.onOutputsChanged();
        host.fireAllTimers();
        QCoreApplication::processEvents();
        QCOMPARE(obs.receivedVerdicts.size(), 1);
        QVERIFY(!handler.holdsUnclassifiedRecord(w1.id));

        // Second unplug cycle captures fresh geometry and marks unclassified again.
        host.windows[w1.id].frameGeometry = QRectF(50, 60, 700, 600);
        handler.captureEvacuees(out1, QStringLiteral("DP-1"));
        QVERIFY(handler.holdsUnclassifiedRecord(w1.id));
        const auto rowsCycle2 = handler.buildSettleRows();
        QCOMPARE(rowsCycle2.size(), 1);
        QCOMPARE(rowsCycle2.first().s0X, 50);
        QCOMPARE(rowsCycle2.first().s0Width, 700);

        // When no outputs exist to schedule a timer, beginScreenChange does not wedge.
        host.outputList.clear();
        handler.onOutputsChanged();
        QVERIFY(!handler.isScreenChangeInProgress());

        host.removeObserver(&handler);
    }

    // The output goes away two times, with the window on it. The settle reports the state of the second departure. When
    // the output comes and goes in one screen change, the window is there by the compositor alone, and the older state
    // stays.
    void eachDepartureSetsTheStateAgain_data()
    {
        QTest::addColumn<bool>("startsWithAnotherChange");
        QTest::addColumn<bool>("settlesBetween");
        QTest::addColumn<bool>("isTouched");
        QTest::addColumn<bool>("isOlderStateKept");
        QTest::newRow("the user moved it back") << false << true << false << false;
        QTest::newRow("the output came and went in one change") << false << false << false << true;
        QTest::newRow("the user moved it back in that change") << false << false << true << false;
        QTest::newRow("all in a change that ran already") << true << false << false << true;
    }
    void eachDepartureSetsTheStateAgain()
    {
        QFETCH(const bool, startsWithAnotherChange);
        QFETCH(const bool, settlesBetween);
        QFETCH(const bool, isTouched);
        QFETCH(const bool, isOlderStateKept);
        TwoOutputs f;
        if (startsWithAnotherChange) {
            f.handler.onOutputsChanged();
        }
        f.unplug();
        if (!startsWithAnotherChange) {
            QVERIFY(f.settle());
        }
        f.plugIn();
        if (settlesBetween) {
            QVERIFY(f.settle());
        }
        if (isTouched) {
            f.handler.onWindowMoveResizeStarted(f.window, false, MoveResizeEdge::None);
        }
        f.put(f.out1, QStringLiteral("DP-1"));
        f.maximizeVertically();
        f.unplug();

        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QVERIFY(rows.constFirst().hasS0);
        QCOMPARE(rows.constFirst().s0MaximizeMode, isOlderStateKept ? 0 : 1);
        QCOMPARE(rows.constFirst().s0Height, isOlderStateKept ? 500 : 1080);
    }

    // The window has a record for two outputs. One of them is back, and the window goes there when the other one
    // leaves. The state is that of the output that leaves.
    void theStateIsThatOfTheOutputThatLeaves()
    {
        TwoOutputs f;
        const QString third = QStringLiteral("DP-3");
        const OutputId out3 = OutputId::pack(3, 1);
        const auto two = f.host.outputList;
        const auto three = two + QList{TwoOutputs::output(out3, third)};
        f.host.outputList = three;
        f.put(out3, third);
        f.handler.captureEvacuees(out3, third);
        f.put(f.out1, QStringLiteral("DP-1"));
        f.host.outputList = two;
        f.handler.onOutputsChanged();
        QVERIFY(f.settle());
        f.host.outputList = three;
        f.handler.onOutputsChanged();
        QVERIFY(f.settle());

        f.maximizeVertically();
        f.handler.captureEvacuees(f.out1, QStringLiteral("DP-1"));
        f.put(out3, third);
        f.host.outputList = {TwoOutputs::output(f.out2, QStringLiteral("HDMI-1")), TwoOutputs::output(out3, third)};
        f.handler.onOutputsChanged();
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().s0ScreenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().s0MaximizeMode, 1);
    }

    // Two outputs go away in one change. The window was on the first one, and the compositor put it on the second one.
    // The state is that of the first one, where the window had its place.
    void theStateIsThatOfTheOutputWithThePlace()
    {
        TwoOutputs f;
        const QString third = QStringLiteral("AA-3");
        const OutputId out3 = OutputId::pack(3, 1);
        const auto output3 = TwoOutputs::output(out3, third);
        f.host.outputList.append(output3);
        f.handler.captureEvacuees(f.out1, QStringLiteral("DP-1"));
        f.put(out3, third);
        f.host.outputList = {TwoOutputs::output(f.out2, QStringLiteral("HDMI-1")), output3};
        f.handler.onOutputsChanged();
        f.maximizeVertically();
        f.handler.captureEvacuees(out3, third);
        f.put(f.out2, QStringLiteral("HDMI-1"));
        f.host.outputList = {TwoOutputs::output(f.out2, QStringLiteral("HDMI-1"))};
        f.handler.onOutputsChanged();
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().s0ScreenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().s0MaximizeMode, 0);
    }

    // No output is on for a time. The compositor puts the window on the output that is back first, and this one goes
    // away again. The window still waits for the output where it had its place.
    void anOutputInBetweenGetsNoRecord()
    {
        TwoOutputs f;
        const auto one = TwoOutputs::output(f.out1, QStringLiteral("DP-1"));
        const auto other = TwoOutputs::output(f.out2, QStringLiteral("HDMI-1"));
        f.host.outputList = {one};
        f.turnOffTheOnlyOne(f.out1, QStringLiteral("DP-1"));
        f.host.outputList = {other};
        f.handler.onOutputsChanged();
        f.put(f.out2, QStringLiteral("HDMI-1"));
        f.maximizeVertically();
        f.turnOffTheOnlyOne(f.out2, QStringLiteral("HDMI-1"));
        f.host.outputList = {one};
        f.handler.onOutputsChanged();
        f.put(f.out1, QStringLiteral("DP-1"));
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().s0ScreenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().s0MaximizeMode, 0);
    }

    // The engine names the output of a dropped place by the uuid of the row, which is the name of the output.
    void aDroppedPlaceEndsTheRecord()
    {
        TwoOutputs f;
        const QString screen = QStringLiteral("Acme:Display:1001");
        f.host.outputList[0].screenId = screen;
        f.put(f.out1, screen);
        f.handler.captureEvacuees(f.out1, screen);
        f.put(f.out2, QStringLiteral("HDMI-1"));
        f.handler.onOutputsChanged();
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QVERIFY(rows.constFirst().hasS0);
        f.handler.noteParkDropped(QStringLiteral("a|1"), rows.constFirst().s0Uuid);
        f.put(f.out1, screen);
        QVERIFY(!f.handler.holdsUnclassifiedRecord(f.window));
    }

    // The output comes back, and goes away again before the reply to the report. The reply is not about this departure.
    void aLateReplyLeavesTheNewRecord()
    {
        TwoOutputs f;
        f.unplug();
        f.host.fireAllTimers();
        QCoreApplication::processEvents();
        f.plugIn();
        f.host.fireAllTimers();
        f.put(f.out1, QStringLiteral("DP-1"));
        f.maximizeVertically();
        f.handler.captureEvacuees(f.out1, QStringLiteral("DP-1"));
        QCoreApplication::processEvents();
        QVERIFY(f.handler.holdsUnclassifiedRecord(f.window));
    }

    // A user output-move order during a screen change evaluates settle rows against the pre-order output state.
    void userOutputMoveUsesPreOrderStateForSettle()
    {
        TwoOutputs f;
        const OutputId out3 = OutputId::pack(3, 1);
        const auto output3 = TwoOutputs::output(out3, QStringLiteral("DP-3"));

        // Case 1: another output arrives while window stays on DP-1, then user moves window to DP-3 and then to HDMI-1.
        f.host.outputList.append(output3);
        f.handler.onOutputsChanged();
        QVERIFY(f.handler.isScreenChangeInProgress());
        f.handler.noteUserOutputMove(f.window);
        f.put(out3, QStringLiteral("DP-3"));
        // Second move keeps the first pre-order state (DP-1).
        f.handler.noteUserOutputMove(f.window);
        f.put(f.out2, QStringLiteral("HDMI-1"));
        QVERIFY(f.handler.buildSettleRows().isEmpty());
        QVERIFY(f.settle());

        // Case 2: DP-1 turns off (window stays on disabled DP-1), user moves window to DP-3 -> skipped (not floated).
        f.put(f.out1, QStringLiteral("DP-1"));
        f.handler.captureEvacuees(f.out1, QStringLiteral("DP-1"));
        f.host.outputList = {TwoOutputs::output(f.out2, QStringLiteral("HDMI-1")), output3};
        f.host.windows[f.window].screenId.clear();
        f.handler.onOutputsChanged();
        f.handler.noteUserOutputMove(f.window);
        f.put(out3, QStringLiteral("DP-3"));
        QVERIFY(f.handler.buildSettleRows().isEmpty());
        QVERIFY(f.settle());

        // Case 3: DP-1 comes back on (window returned to DP-1 with evacuee record), user moves window to DP-3 ->
        // settle row still reports DP-1 with kwinOnly=true even after a later move/resize start or noteUserTouched().
        f.host.outputList = {TwoOutputs::output(f.out1, QStringLiteral("DP-1")),
                             TwoOutputs::output(f.out2, QStringLiteral("HDMI-1")), output3};
        f.put(f.out1, QStringLiteral("DP-1"));
        f.handler.onOutputsChanged();
        f.handler.noteUserOutputMove(f.window);
        f.put(out3, QStringLiteral("DP-3"));
        f.handler.onWindowMoveResizeStarted(f.window, false, MoveResizeEdge::None);
        f.handler.noteUserTouched(f.window);
        // Target output departing does not capture a bogus evacuee record for DP-3.
        f.handler.captureEvacuees(out3, QStringLiteral("DP-3"));
        QVERIFY(!f.handler.holdsUnclassifiedRecord(f.window));
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().screenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().outputUuid, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().s0ScreenId, QStringLiteral("DP-1"));
        QVERIFY(rows.constFirst().kwinOnly);
        QVERIFY(f.settle());
    }

    // Clearing a user output move and marking the window touched reports kwinOnly=false; clearing a deferred crossing
    // suppresses replay.
    void clearUserOutputMoveAndNoteUserTouchedReportUserMove()
    {
        TwoOutputs f;
        f.handler.onOutputsChanged();
        f.handler.noteUserOutputMove(f.window);
        f.put(f.out2, QStringLiteral("HDMI-1"));
        QVERIFY(f.handler.buildSettleRows().isEmpty());

        f.handler.clearUserOutputMove(f.window);
        f.handler.noteUserTouched(f.window);
        f.handler.deferCrossing(f.window, QStringLiteral("DP-1"));
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().screenId, QStringLiteral("HDMI-1"));
        QVERIFY(!rows.constFirst().kwinOnly);

        f.handler.clearDeferredCrossing(f.window);
        QVERIFY(!f.handler.crossingAwaitsSettle(f.window));

        PhosphorProtocol::OutputSettleVerdict userMove;
        userMove.windowId = QStringLiteral("a|1");
        userMove.verdict = PhosphorProtocol::OutputSettleVerdict::UserMove;
        userMove.screenId = QStringLiteral("HDMI-1");
        f.transport.repliesByMethod.insert(
            QStringLiteral("reportOutputSettle"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::OutputSettleVerdictList{userMove})}, {}, {}});
        QVERIFY(f.settle());
        QVERIFY(f.observer.replayedCrossings.isEmpty());
    }

    // When all outputs vanish briefly and return with new handles, the pre-order output state survives and matches the
    // returning physical screen.
    void userOutputMoveSurvivesAllOutputsGoneBriefly()
    {
        TwoOutputs f;
        f.handler.captureEvacuees(f.out1, QStringLiteral("DP-1"));
        f.handler.onOutputsChanged();
        f.handler.noteUserOutputMove(f.window);
        f.put(f.out2, QStringLiteral("HDMI-1"));

        // All outputs vanish for a moment: handler does not wedge and keeps the pre-order state.
        f.host.outputList.clear();
        f.handler.onOutputsChanged();
        QVERIFY(!f.handler.isScreenChangeInProgress());

        // Outputs return with fresh OutputIds.
        const OutputId newOut1 = OutputId::pack(10, 1);
        const OutputId newOut2 = OutputId::pack(11, 1);
        f.host.outputList = {TwoOutputs::output(newOut1, QStringLiteral("DP-1")),
                             TwoOutputs::output(newOut2, QStringLiteral("HDMI-1"))};
        f.put(newOut2, QStringLiteral("HDMI-1"));
        f.handler.onOutputsChanged();
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().screenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().sourceScreenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().outputUuid, QStringLiteral("DP-1"));
        QVERIFY(f.settle());

        // Without evacuee records, the same empty-outputs bounce keeps baseline aligned with DP-1 and emits no row.
        TwoOutputs fNoEvac;
        fNoEvac.handler.onOutputsChanged();
        fNoEvac.handler.noteUserOutputMove(fNoEvac.window);
        fNoEvac.put(fNoEvac.out2, QStringLiteral("HDMI-1"));
        fNoEvac.host.outputList.clear();
        fNoEvac.handler.onOutputsChanged();
        QVERIFY(!fNoEvac.handler.isScreenChangeInProgress());
        fNoEvac.host.outputList = {TwoOutputs::output(newOut1, QStringLiteral("DP-1")),
                                   TwoOutputs::output(newOut2, QStringLiteral("HDMI-1"))};
        fNoEvac.put(newOut2, QStringLiteral("HDMI-1"));
        fNoEvac.handler.onOutputsChanged();
        QVERIFY(fNoEvac.handler.buildSettleRows().isEmpty());
        QVERIFY(fNoEvac.settle());
    }

    // noteUserOutputMove() and noteUserTouched() outside a screen change do not leak into the next settle.
    void userOutputMoveAndTouchedIgnoredOutsideScreenChange()
    {
        TwoOutputs f;
        QVERIFY(!f.handler.isScreenChangeInProgress());
        f.handler.noteUserOutputMove(f.window);
        f.handler.noteUserTouched(f.window);

        f.handler.onOutputsChanged();
        f.put(f.out2, QStringLiteral("HDMI-1"));
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().screenId, QStringLiteral("HDMI-1"));
        QCOMPARE(rows.constFirst().sourceScreenId, QStringLiteral("DP-1"));
        QVERIFY(rows.constFirst().kwinOnly);
        QVERIFY(f.settle());
    }

    // onWindowClosed() clears m_userOutputMoves so a closed window leaves no stale pre-order entry.
    void windowClosedClearsUserOutputMove()
    {
        TwoOutputs f;
        f.handler.onOutputsChanged();
        f.handler.noteUserOutputMove(f.window);
        f.put(f.out2, QStringLiteral("HDMI-1"));
        QVERIFY(f.handler.buildSettleRows().isEmpty());

        f.handler.onWindowClosed(f.window);
        f.handler.deferCrossing(f.window, QStringLiteral("DP-1"));
        QVERIFY(f.handler.crossingAwaitsSettle(f.window));
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().screenId, QStringLiteral("HDMI-1"));
        QVERIFY(f.settle());
    }

    // captureEvacuees() captures a departing pre-order output using pre-order geometry/state and physical-screen match.
    void captureEvacueesUsesPreOrderOutputAndState()
    {
        TwoOutputs f;
        f.host.windows[f.window].frameGeometry = QRectF(30, 40, 600, 400);
        f.host.windows[f.window].pendingGeometry = QRectF(30, 40, 600, 400);
        f.host.windows[f.window].state |= WindowStateFlags::MaximizedVertical | WindowStateFlags::Fullscreen;
        f.handler.onOutputsChanged();
        f.handler.noteUserOutputMove(f.window);

        // User moves the window to HDMI-1 and its live frame/state changes there.
        f.put(f.out2, QStringLiteral("HDMI-1"));
        f.host.windows[f.window].frameGeometry = QRectF(1920, 0, 800, 600);
        f.host.windows[f.window].pendingGeometry = QRectF(1920, 0, 800, 600);
        f.host.windows[f.window].state = WindowStateFlags::UserCanSetNoBorder;

        // Pre-order output DP-1 departs under a fresh OutputId handle (physical-screen match).
        const OutputId freshOut1 = OutputId::pack(9, 1);
        f.host.outputList = {TwoOutputs::output(freshOut1, QStringLiteral("DP-1")),
                             TwoOutputs::output(f.out2, QStringLiteral("HDMI-1"))};
        f.handler.captureEvacuees(freshOut1, QStringLiteral("DP-1"));

        // Clear the user output move so buildSettleRows() exposes the captured evacuee record on HDMI-1.
        f.handler.clearUserOutputMove(f.window);
        f.host.outputList = {TwoOutputs::output(f.out2, QStringLiteral("HDMI-1"))};
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QVERIFY(rows.constFirst().hasS0);
        QCOMPARE(rows.constFirst().s0ScreenId, QStringLiteral("DP-1"));
        QCOMPARE(
            QRect(rows.constFirst().s0X, rows.constFirst().s0Y, rows.constFirst().s0Width, rows.constFirst().s0Height),
            QRect(30, 40, 600, 400));
        QCOMPARE(rows.constFirst().s0MaximizeMode, 1);
        QVERIFY(rows.constFirst().s0Fullscreen);
        QVERIFY(f.settle());
    }

    // onReplayCrossing() is suppressed for a window in m_userOutputMoves, and deferCrossing() is ignored while active.
    void userOutputMoveSuppressesDeferAndReplayCrossing()
    {
        // Case 1: deferCrossing() is ignored while m_userOutputMoves holds the window.
        {
            TwoOutputs f;
            f.handler.onOutputsChanged();
            f.handler.noteUserOutputMove(f.window);
            f.put(f.out2, QStringLiteral("HDMI-1"));
            f.handler.deferCrossing(f.window, QStringLiteral("DP-1"));
            QVERIFY(!f.handler.crossingAwaitsSettle(f.window));
            QVERIFY(f.settle());
            QVERIFY(f.observer.replayedCrossings.isEmpty());
        }

        // Case 2: crossing deferred before noteUserOutputMove() is suppressed on settle reply (UserMove verdict).
        {
            TwoOutputs f;
            PhosphorProtocol::OutputSettleVerdict userMove;
            userMove.windowId = QStringLiteral("a|1");
            userMove.verdict = PhosphorProtocol::OutputSettleVerdict::UserMove;
            userMove.screenId = QStringLiteral("DP-1");
            f.transport.repliesByMethod.insert(
                QStringLiteral("reportOutputSettle"),
                TransportReply{true,
                               {QVariant::fromValue(PhosphorProtocol::OutputSettleVerdictList{userMove})},
                               {},
                               {}});

            f.handler.onOutputsChanged();
            f.handler.deferCrossing(f.window, QStringLiteral("DP-3"));
            QVERIFY(f.handler.crossingAwaitsSettle(f.window));
            f.handler.noteUserOutputMove(f.window);
            f.put(f.out2, QStringLiteral("HDMI-1"));
            QVERIFY(f.settle());
            QVERIFY(f.observer.replayedCrossings.isEmpty());
        }

        // Case 3: crossing deferred before noteUserOutputMove() is also suppressed in finishScreenChange() when no
        // settle report is sent (e.g. readyCheck returns false).
        {
            TwoOutputs f;
            f.handler.setReadyCheck([]() {
                return false;
            });
            f.handler.onOutputsChanged();
            f.handler.deferCrossing(f.window, QStringLiteral("DP-1"));
            f.handler.noteUserOutputMove(f.window);
            f.put(f.out2, QStringLiteral("HDMI-1"));
            QVERIFY(f.settle());
            QVERIFY(f.observer.replayedCrossings.isEmpty());
        }
    }

    // Overlapping onOutputsChanged() while a settle is in flight preserves the pre-order baseline for windows in
    // m_userOutputMoves instead of snapping baseline to the post-move output.
    void takeBaselinePreservesPreOrderOnOverlappingOutputsChanged()
    {
        TwoOutputs f;
        const OutputId out3 = OutputId::pack(3, 1);
        const auto output3 = TwoOutputs::output(out3, QStringLiteral("DP-3"));
        f.host.outputList.append(output3);

        // Baseline starts on DP-1. Compositor moves window to HDMI-1, then user orders HDMI-1 -> DP-3.
        f.handler.onOutputsChanged();
        f.put(f.out2, QStringLiteral("HDMI-1"));
        f.handler.noteUserOutputMove(f.window);
        f.put(out3, QStringLiteral("DP-3"));

        // Fire timer to send settle #1 (in-flight; m_pendingScreenChange is now false).
        f.host.fireAllTimers();
        QVERIFY(f.handler.isScreenChangeInProgress());

        // Second outputs change runs takeBaseline() while window is live on DP-3.
        f.handler.onOutputsChanged();
        const auto rows = f.handler.buildSettleRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.constFirst().sourceScreenId, QStringLiteral("DP-1"));
        QCOMPARE(rows.constFirst().screenId, QStringLiteral("HDMI-1"));
        QVERIFY(f.settle());
    }

    // clearDeferredCrossing() cancels an in-flight settle replay without disturbing a newer overlapping settle.
    void clearDeferredCrossingCancelsInFlightSettleReplay()
    {
        TwoOutputs f;
        PhosphorProtocol::OutputSettleVerdict userMove;
        userMove.windowId = QStringLiteral("a|1");
        userMove.verdict = PhosphorProtocol::OutputSettleVerdict::UserMove;
        userMove.screenId = QStringLiteral("HDMI-1");
        f.transport.repliesByMethod.insert(
            QStringLiteral("reportOutputSettle"),
            TransportReply{true, {QVariant::fromValue(PhosphorProtocol::OutputSettleVerdictList{userMove})}, {}, {}});

        // Settle #1 is sent with deferred crossing DP-1 -> HDMI-1.
        f.handler.onOutputsChanged();
        f.put(f.out2, QStringLiteral("HDMI-1"));
        f.handler.deferCrossing(f.window, QStringLiteral("DP-1"));
        f.host.fireAllTimers();
        QVERIFY(f.handler.crossingAwaitsSettle(f.window));

        // Clear the deferred crossing while settle #1 is in flight.
        f.handler.clearDeferredCrossing(f.window);
        QVERIFY(!f.handler.crossingAwaitsSettle(f.window));

        // Start overlapping settle #2 with a new deferred crossing DP-3 -> HDMI-1 before settle #1 replies.
        f.handler.onOutputsChanged();
        f.handler.deferCrossing(f.window, QStringLiteral("DP-3"));
        f.host.fireAllTimers();
        QVERIFY(f.handler.crossingAwaitsSettle(f.window));

        // Process both replies: settle #1 must not replay or disturb settle #2; settle #2 replays DP-3 -> HDMI-1.
        QCoreApplication::processEvents();
        QVERIFY(!f.handler.isScreenChangeInProgress());
        QVERIFY(!f.handler.crossingAwaitsSettle(f.window));
        QCOMPARE(f.observer.replayedCrossings.size(), 1);
        QCOMPARE(std::get<1>(f.observer.replayedCrossings.first()), QStringLiteral("DP-3"));
        QCOMPARE(std::get<2>(f.observer.replayedCrossings.first()), QStringLiteral("HDMI-1"));
    }
};

QTEST_GUILESS_MAIN(TestPlacementHandlers)
#include "test_placement_handlers.moc"
