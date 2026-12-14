// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/PlacementDragTracker.h>

#include <QObject>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QTest>
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>

using namespace PhosphorCompositor;

namespace TestPlacementDragTrackerSupport {

struct DragEvent
{
    QString kind;
    WindowId window;
    QString stableId;
    QRectF rect;
    QPointF pos;
    bool cancelled = false;
};

class RecordingDragObserver final : public IPlacementDragObserver
{
public:
    QVector<DragEvent> events;
    std::function<void(WindowId, const QString&, const QRectF&)> onStartHook;
    std::function<void(const QString&, const QPointF&)> onMoveHook;

    void onDragStarted(WindowId window, const QString& stableId, const QRectF& frameGeometry) override
    {
        if (onStartHook) {
            onStartHook(window, stableId, frameGeometry);
        }
        DragEvent e;
        e.kind = QStringLiteral("started");
        e.window = window;
        e.stableId = stableId;
        e.rect = frameGeometry;
        events.push_back(e);
    }

    void onDragMoved(const QString& stableId, const QPointF& cursorPos) override
    {
        if (onMoveHook) {
            onMoveHook(stableId, cursorPos);
        }
        DragEvent e;
        e.kind = QStringLiteral("moved");
        e.stableId = stableId;
        e.pos = cursorPos;
        events.push_back(e);
    }

    void onDragStopped(WindowId window, const QString& stableId, bool cancelled) override
    {
        DragEvent e;
        e.kind = QStringLiteral("stopped");
        e.window = window;
        e.stableId = stableId;
        e.cancelled = cancelled;
        events.push_back(e);
    }
};

class StubHost final : public IHost
{
public:
    std::unordered_map<WindowId, WindowSnapshot> windows;
    QPointF cursor;
    std::int64_t nowMs = 1000;

    void addObserver(IHostObserver*) override
    {
    }
    void removeObserver(IHostObserver*) override
    {
    }

    bool isWindowAlive(WindowId id) const override
    {
        return windows.find(id) != windows.end();
    }
    bool isOutputAlive(OutputId) const override
    {
        return true;
    }
    std::optional<WindowSnapshot> windowSnapshot(WindowId id) const override
    {
        const auto it = windows.find(id);
        if (it == windows.end()) {
            return std::nullopt;
        }
        return it->second;
    }
    std::optional<OutputSnapshot> outputSnapshot(OutputId) const override
    {
        return std::nullopt;
    }
    QVector<WindowId> stackingOrder() const override
    {
        return {};
    }
    WindowId activeWindow() const override
    {
        return {};
    }
    QPointF cursorPosition() const override
    {
        return cursor;
    }
    QVector<OutputSnapshot> outputs() const override
    {
        return {};
    }
    OutputId outputAt(const QPointF&) const override
    {
        return {};
    }
    QString currentDesktop(OutputId) const override
    {
        return {};
    }
    QString currentActivity() const override
    {
        return {};
    }
    bool isShowingDesktop() const override
    {
        return false;
    }
    void applyGeometry(WindowId, const QRectF&, GeometryApplyFlags) override
    {
    }
    void moveToOutput(WindowId, OutputId) override
    {
    }
    void moveToDesktop(WindowId, const QString&) override
    {
    }
    void setMaximized(WindowId, bool, bool) override
    {
    }
    void setFullscreen(WindowId, bool) override
    {
    }
    void setKeepAbove(WindowId, bool) override
    {
    }
    void setKeepBelow(WindowId, bool) override
    {
    }
    void setNoBorder(WindowId, bool) override
    {
    }
    void activateWindow(WindowId) override
    {
    }
    void raiseWindow(WindowId) override
    {
    }
    std::int64_t monotonicMs() const override
    {
        return nowMs;
    }
    TimerToken scheduleOutputTimer(OutputId, int) override
    {
        return {};
    }
    void cancelOutputTimer(TimerToken) override
    {
    }
    void requestRepaint(OutputId) override
    {
    }
};

WindowSnapshot makeWindow(WindowId id, OutputId out, const QString& stableId, const QRectF& frame)
{
    WindowSnapshot snap;
    snap.id = id;
    snap.outputId = out;
    snap.stableId = stableId;
    snap.frameGeometry = frame;
    snap.pendingGeometry = frame;
    snap.state = WindowStateFlags::InteractiveMove;
    return snap;
}

} // namespace TestPlacementDragTrackerSupport

using TestPlacementDragTrackerSupport::makeWindow;
using TestPlacementDragTrackerSupport::RecordingDragObserver;
using TestPlacementDragTrackerSupport::StubHost;

class TestPlacementDragTracker : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void startMoveThrottleAndForceEnd()
    {
        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs, 32);

        const WindowId win = WindowId::pack(1, 1);
        const OutputId out = OutputId::pack(1, 1);
        host.windows[win] = makeWindow(win, out, QStringLiteral("org.example.App|1"), QRectF(100, 100, 600, 400));
        host.cursor = QPointF(250, 120);
        tracker.setPointerButtonsHeld(true);

        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        QVERIFY(tracker.isDragging());
        QVERIFY(tracker.compositorMoveResizeActive());
        QVERIFY(tracker.pointerDrag());
        QCOMPARE(tracker.draggedWindow(), win);
        QCOMPARE(tracker.draggedStableId(), QStringLiteral("org.example.App|1"));
        QCOMPARE(obs.events.size(), 1);
        QCOMPARE(obs.events[0].kind, QStringLiteral("started"));
        QCOMPARE(obs.events[0].rect, QRectF(100, 100, 600, 400));

        // Within 32 ms throttle window, cursor updates without emitting a move event.
        host.nowMs += 10;
        tracker.updateCursorPosition(QPointF(270, 130));
        QCOMPARE(tracker.lastCursorPos(), QPointF(270, 130));
        QCOMPARE(obs.events.size(), 1);

        // At 32 ms since start, the move event is emitted.
        host.nowMs += 22;
        tracker.updateCursorPosition(QPointF(310, 150));
        QCOMPARE(obs.events.size(), 2);
        QCOMPARE(obs.events[1].kind, QStringLiteral("moved"));
        QCOMPARE(obs.events[1].pos, QPointF(310, 150));

        // Force-end on button release clears drag state while compositor move
        // remains active until onWindowMoveResizeEnded arrives.
        tracker.forceEnd(QPointF(320, 160));
        QVERIFY(!tracker.isDragging());
        QVERIFY(tracker.compositorMoveResizeActive());
        QCOMPARE(tracker.lastCursorPos(), QPointF(320, 160));
        QCOMPARE(obs.events.size(), 3);
        QCOMPARE(obs.events[2].kind, QStringLiteral("stopped"));
        QCOMPARE(obs.events[2].window, win);
        QVERIFY(!obs.events[2].cancelled);

        // Compositor finish clears compositorMoveResizeActive without a second stop.
        tracker.onWindowMoveResizeEnded(win, /*isResize=*/false);
        QVERIFY(!tracker.compositorMoveResizeActive());
        QCOMPARE(obs.events.size(), 3);
    }

    void zeroAndNegativeThrottleEmitImmediately()
    {
        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs, -10);

        const WindowId win = WindowId::pack(10, 1);
        const OutputId out = OutputId::pack(1, 1);
        host.windows[win] = makeWindow(win, out, QStringLiteral("org.example.App|10"), QRectF(0, 0, 400, 300));

        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        tracker.updateCursorPosition(QPointF(15, 25));
        QCOMPARE(obs.events.size(), 2);
        QCOMPARE(obs.events[1].kind, QStringLiteral("moved"));
        QCOMPARE(obs.events[1].pos, QPointF(15, 25));
    }

    void resizeAndFilteredWindowsMarkCompositorActiveWithoutDragging()
    {
        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs);

        const WindowId resizeWin = WindowId::pack(2, 1);
        const OutputId out = OutputId::pack(1, 1);
        host.windows[resizeWin] =
            makeWindow(resizeWin, out, QStringLiteral("org.example.App|2"), QRectF(0, 0, 400, 300));
        host.windows[resizeWin].state = WindowStateFlags::InteractiveResize;

        tracker.onWindowMoveResizeStarted(resizeWin, /*isResize=*/true, MoveResizeEdge::Right);
        QVERIFY(!tracker.isDragging());
        QVERIFY(tracker.compositorMoveResizeActive());
        QVERIFY(obs.events.isEmpty());
        tracker.onWindowMoveResizeEnded(resizeWin, /*isResize=*/true);
        QVERIFY(!tracker.compositorMoveResizeActive());

        tracker.setWindowFilter([](const WindowSnapshot&) {
            return false;
        });
        const WindowId filteredWin = WindowId::pack(3, 1);
        host.windows[filteredWin] =
            makeWindow(filteredWin, out, QStringLiteral("org.example.App|3"), QRectF(50, 50, 400, 300));
        tracker.onWindowMoveResizeStarted(filteredWin, /*isResize=*/false, MoveResizeEdge::None);
        QVERIFY(!tracker.isDragging());
        QVERIFY(tracker.compositorMoveResizeActive());
        QVERIFY(obs.events.isEmpty());
        tracker.onWindowMoveResizeEnded(filteredWin, /*isResize=*/false);
        QVERIFY(!tracker.compositorMoveResizeActive());
    }

    void revertDetectionAndPointerlessGrabPoint()
    {
        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs);

        const WindowId win = WindowId::pack(4, 1);
        const OutputId out1 = OutputId::pack(1, 1);
        const OutputId out2 = OutputId::pack(2, 1);
        host.windows[win] = makeWindow(win, out1, QStringLiteral("org.example.App|4"), QRectF(100, 100, 500, 400));
        host.cursor = QPointF(10, 10);
        tracker.setAnchorResolver([](WindowId) {
            return std::optional<QPointF>(QPointF(200, 150));
        });

        // 1. Escape revert (commanded rect equals start rect) reports cancelled = true.
        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        QVERIFY(!tracker.pointerDrag());
        // Window moved by touch without pointer motion, so dragPoint follows the anchor delta.
        host.windows[win].frameGeometry = QRectF(300, 250, 500, 400);
        QCOMPARE(tracker.dragPoint(), QPointF(400, 300));

        // Invalid live frame falls back to the drag start anchor rather than (0, 0) shift.
        host.windows[win].frameGeometry = QRectF();
        QCOMPARE(tracker.dragPoint(), QPointF(200, 150));
        host.windows[win].frameGeometry = QRectF(300, 250, 500, 400);

        // Escape reverts pendingGeometry back to start frame.
        host.windows[win].pendingGeometry = QRectF(100, 100, 500, 400);
        tracker.onWindowMoveResizeEnded(win, /*isResize=*/false);
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(obs.events[1].cancelled);

        // 2. Accepted keyboard/touch move (moved to new rect) reports cancelled = false.
        obs.events.clear();
        host.windows[win].frameGeometry = QRectF(100, 100, 500, 400);
        host.windows[win].pendingGeometry = QRectF(100, 100, 500, 400);
        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        host.windows[win].frameGeometry = QRectF(450, 200, 500, 400);
        host.windows[win].pendingGeometry = QRectF(450, 200, 500, 400);
        tracker.onWindowMoveResizeEnded(win, /*isResize=*/false);
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(!obs.events[1].cancelled);
        QCOMPARE(tracker.lastCursorPos(), QPointF(550, 250));

        // 3. Fully maximized window reverted on start output reports cancelled = true.
        //    Re-maximized on another output reports cancelled = false.
        obs.events.clear();
        host.windows[win].frameGeometry = QRectF(20, 20, 1880, 1040);
        host.windows[win].pendingGeometry = QRectF(20, 20, 1880, 1040);
        host.windows[win].state = WindowStateFlags::InteractiveMove | WindowStateFlags::RequestedMaximized;
        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        host.windows[win].pendingGeometry = QRectF(0, 0, 1920, 1080);
        tracker.onWindowMoveResizeEnded(win, /*isResize=*/false);
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(obs.events[1].cancelled);

        obs.events.clear();
        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        host.windows[win].outputId = out2;
        host.windows[win].pendingGeometry = QRectF(1920, 0, 1920, 1080);
        tracker.onWindowMoveResizeEnded(win, /*isResize=*/false);
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(!obs.events[1].cancelled);

        // 4. Axis-only maximized window moved along the free axis is not treated as reverted.
        obs.events.clear();
        host.windows[win].outputId = out1;
        host.windows[win].frameGeometry = QRectF(0, 0, 960, 1080);
        host.windows[win].pendingGeometry = QRectF(0, 0, 960, 1080);
        host.windows[win].state = WindowStateFlags::InteractiveMove | WindowStateFlags::RequestedMaximizedVertical;
        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        host.windows[win].frameGeometry = QRectF(300, 0, 960, 1080);
        host.windows[win].pendingGeometry = QRectF(300, 0, 960, 1080);
        tracker.onWindowMoveResizeEnded(win, /*isResize=*/false);
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(!obs.events[1].cancelled);
    }

    void reentrantObserverAndOverlappingStartSafety()
    {
        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs, 0);

        const WindowId winA = WindowId::pack(6, 1);
        const WindowId winB = WindowId::pack(7, 1);
        const OutputId out = OutputId::pack(1, 1);
        host.windows[winA] = makeWindow(winA, out, QStringLiteral("org.example.App|6"), QRectF(10, 20, 300, 200));
        host.windows[winB] = makeWindow(winB, out, QStringLiteral("org.example.App|7"), QRectF(50, 60, 300, 200));

        // Re-entrant forceEnd inside onDragStarted must not corrupt the stableId/rect arguments.
        QString observedStableAfterReentry;
        QRectF observedRectAfterReentry;
        obs.onStartHook = [&](WindowId, const QString& stableId, const QRectF& rect) {
            tracker.forceEnd(QPointF(99, 88));
            observedStableAfterReentry = stableId;
            observedRectAfterReentry = rect;
        };
        tracker.onWindowMoveResizeStarted(winA, /*isResize=*/false, MoveResizeEdge::None);
        QCOMPARE(observedStableAfterReentry, QStringLiteral("org.example.App|6"));
        QCOMPARE(observedRectAfterReentry, QRectF(10, 20, 300, 200));
        tracker.onWindowMoveResizeEnded(winA, /*isResize=*/false);

        // Re-entrant reset inside onDragMoved must not corrupt the stableId argument.
        obs.onStartHook = nullptr;
        obs.events.clear();
        QString observedMoveStableAfterReset;
        obs.onMoveHook = [&](const QString& stableId, const QPointF&) {
            tracker.reset();
            observedMoveStableAfterReset = stableId;
        };
        tracker.onWindowMoveResizeStarted(winA, /*isResize=*/false, MoveResizeEdge::None);
        tracker.updateCursorPosition(QPointF(40, 50));
        QCOMPARE(observedMoveStableAfterReset, QStringLiteral("org.example.App|6"));

        // Overlapping start for winB while winA is actively dragged must not overwrite m_interactiveWindow.
        obs.onMoveHook = nullptr;
        obs.events.clear();
        tracker.onWindowMoveResizeStarted(winA, /*isResize=*/false, MoveResizeEdge::None);
        tracker.onWindowMoveResizeStarted(winB, /*isResize=*/false, MoveResizeEdge::None);
        QCOMPARE(tracker.draggedWindow(), winA);
        QVERIFY(tracker.compositorMoveResizeActive());
        tracker.onWindowMoveResizeEnded(winB, /*isResize=*/false);
        QVERIFY(tracker.isDragging());
        QVERIFY(tracker.compositorMoveResizeActive());
        tracker.onWindowMoveResizeEnded(winA, /*isResize=*/false);
        QVERIFY(!tracker.isDragging());
        QVERIFY(!tracker.compositorMoveResizeActive());
    }

    void deadWindowLivenessAndNullHostSafety()
    {
        // Null host is completely safe.
        RecordingDragObserver nullObs;
        PlacementDragTracker nullTracker(nullptr, &nullObs);
        const WindowId win = WindowId::pack(8, 1);
        nullTracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        nullTracker.noteExistingMoveResize(win);
        nullTracker.updateCursorPosition(QPointF(1, 2));
        nullTracker.forceEnd(QPointF(1, 2));
        QVERIFY(!nullTracker.isDragging());
        QVERIFY(!nullTracker.compositorMoveResizeActive());
        QVERIFY(nullObs.events.isEmpty());

        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs, 0);
        const OutputId out = OutputId::pack(1, 1);
        const WindowId win1 = WindowId::pack(8, 1);
        const WindowId win2 = WindowId::pack(9, 1);
        host.windows[win1] = makeWindow(win1, out, QStringLiteral("org.example.App|8"), QRectF(0, 0, 300, 200));
        host.windows[win2] = makeWindow(win2, out, QStringLiteral("org.example.App|9"), QRectF(20, 20, 300, 200));
        tracker.setAnchorResolver([](WindowId) {
            return std::optional<QPointF>(QPointF(111, 222));
        });

        // 1. Window disappears without onWindowClosed before onWindowMoveResizeEnded.
        tracker.onWindowMoveResizeStarted(win1, /*isResize=*/false, MoveResizeEdge::None);
        host.windows.erase(win1);
        QCOMPARE(tracker.dragPoint(), QPointF(111, 222));
        tracker.onWindowMoveResizeEnded(win1, /*isResize=*/false);
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(!obs.events[1].window.isValid());
        QVERIFY(obs.events[1].cancelled);
        QVERIFY(!tracker.isDragging());
        QVERIFY(!tracker.compositorMoveResizeActive());

        // 2. Dead dragged window does not wedge a subsequent drag on win2.
        obs.events.clear();
        host.windows[win1] = makeWindow(win1, out, QStringLiteral("org.example.App|8"), QRectF(0, 0, 300, 200));
        tracker.onWindowMoveResizeStarted(win1, /*isResize=*/false, MoveResizeEdge::None);
        host.windows.erase(win1);
        tracker.onWindowMoveResizeStarted(win2, /*isResize=*/false, MoveResizeEdge::None);
        QVERIFY(tracker.isDragging());
        QCOMPARE(tracker.draggedWindow(), win2);
        QCOMPARE(obs.events.size(), 3);
        QCOMPARE(obs.events[1].kind, QStringLiteral("stopped"));
        QVERIFY(!obs.events[1].window.isValid());
        QVERIFY(obs.events[1].cancelled);
        QCOMPARE(obs.events[2].kind, QStringLiteral("started"));
        QCOMPARE(obs.events[2].window, win2);

        // 3. Dead dragged window cancels cleanly on forceEnd().
        obs.events.clear();
        host.windows.erase(win2);
        tracker.forceEnd(QPointF(50, 60));
        QCOMPARE(obs.events.size(), 1);
        QCOMPARE(obs.events[0].kind, QStringLiteral("stopped"));
        QVERIFY(!obs.events[0].window.isValid());
        QVERIFY(obs.events[0].cancelled);
        QVERIFY(!tracker.isDragging());

        // 4. Dead interactive window does not block noteExistingMoveResize for a live window.
        const WindowId win3 = WindowId::pack(11, 1);
        host.windows[win3] = makeWindow(win3, out, QStringLiteral("org.example.App|11"), QRectF(0, 0, 200, 200));
        tracker.noteExistingMoveResize(win3);
        QVERIFY(tracker.compositorMoveResizeActive());
        host.windows.erase(win3);
        const WindowId win4 = WindowId::pack(12, 1);
        host.windows[win4] = makeWindow(win4, out, QStringLiteral("org.example.App|12"), QRectF(0, 0, 200, 200));
        tracker.noteExistingMoveResize(win4);
        QVERIFY(tracker.compositorMoveResizeActive());
        tracker.onWindowMoveResizeEnded(win4, /*isResize=*/false);
        QVERIFY(!tracker.compositorMoveResizeActive());
    }

    void closeAdoptionAndReset()
    {
        StubHost host;
        RecordingDragObserver obs;
        PlacementDragTracker tracker(&host, &obs);

        const WindowId win = WindowId::pack(5, 1);
        const OutputId out = OutputId::pack(1, 1);
        host.windows[win] = makeWindow(win, out, QStringLiteral("org.example.App|5"), QRectF(0, 0, 300, 200));

        // Window closes mid-drag: emits stopped with invalid WindowId and cancelled = true.
        tracker.onWindowMoveResizeStarted(win, /*isResize=*/false, MoveResizeEdge::None);
        tracker.onWindowClosed(win);
        QVERIFY(!tracker.isDragging());
        QVERIFY(!tracker.compositorMoveResizeActive());
        QCOMPARE(obs.events.size(), 2);
        QVERIFY(!obs.events[1].window.isValid());
        QCOMPARE(obs.events[1].stableId, QStringLiteral("org.example.App|5"));
        QVERIFY(obs.events[1].cancelled);

        // Adopt in-flight move without emitting onDragStarted.
        obs.events.clear();
        tracker.noteExistingMoveResize(win);
        QVERIFY(!tracker.isDragging());
        QVERIFY(tracker.compositorMoveResizeActive());
        QVERIFY(obs.events.isEmpty());

        // Silent reset clears state without notifying observer.
        tracker.reset();
        QVERIFY(!tracker.isDragging());
        QVERIFY(!tracker.compositorMoveResizeActive());
        QVERIFY(obs.events.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestPlacementDragTracker)
#include "test_placement_drag_tracker.moc"
