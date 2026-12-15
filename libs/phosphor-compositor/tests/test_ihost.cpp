// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/DecorationManager.h>
#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>

#include <QHash>
#include <QTest>
#include <QVector>

#include <array>
#include <cstdint>
#include <unordered_map>
#include <utility>

using namespace PhosphorCompositor;

namespace TestIHostSupport {

struct RecordedCommand
{
    QString kind;
    WindowId window;
    OutputId output;
    QRectF rect;
    GeometryApplyFlags flags = GeometryApplyFlags::None;
    QString text;
    bool flagA = false;
    bool flagB = false;
};

struct ScheduledTimer
{
    OutputId output;
    int delayMs = 0;
};

class MockObserver final : public IHostObserver
{
public:
    QVector<WindowId> added;
    QVector<WindowId> closed;
    QVector<std::pair<WindowId, WindowChangeFlags>> changed;
    QVector<std::pair<OutputId, TimerToken>> timersFired;
    int outputsChangedCount = 0;
    QString lastDesktop;
    OutputId lastDesktopOutput;
    QString lastActivity;
    bool showingDesktop = false;

    void onWindowAdded(WindowId id) override
    {
        added.push_back(id);
    }

    void onWindowClosed(WindowId id) override
    {
        closed.push_back(id);
    }

    void onWindowChanged(WindowId id, WindowChangeFlags changes) override
    {
        changed.emplace_back(id, changes);
    }

    void onOutputsChanged() override
    {
        ++outputsChangedCount;
    }

    void onCurrentDesktopChanged(const QString& desktopId, OutputId outputId) override
    {
        lastDesktop = desktopId;
        lastDesktopOutput = outputId;
    }

    void onCurrentActivityChanged(const QString& activityId) override
    {
        lastActivity = activityId;
    }

    void onShowDesktopChanged(bool active) override
    {
        showingDesktop = active;
    }

    void onOutputTimerFired(OutputId outputId, TimerToken token) override
    {
        timersFired.emplace_back(outputId, token);
    }
};

class ReentrantRemovingObserver final : public IHostObserver
{
public:
    IHost* host = nullptr;
    IHostObserver* targetToRemove = nullptr;
    int closedCount = 0;

    void onWindowClosed(WindowId /*id*/) override
    {
        ++closedCount;
        if (host && targetToRemove) {
            host->removeObserver(targetToRemove);
        }
    }
};

class MockHost final : public IHost
{
public:
    QVector<IHostObserver*> observers;
    QHash<WindowId, WindowSnapshot> windows;
    QHash<OutputId, OutputSnapshot> outputMap;
    QVector<WindowId> stack;
    WindowId active;
    QPointF cursor;
    QString desktop = QStringLiteral("desktop-1");
    QString activity = QStringLiteral("activity-1");
    bool showDesktop = false;
    std::int64_t nowMs = 1000;
    std::uint64_t nextTimerValue = 1;
    QHash<TimerToken, ScheduledTimer> pendingTimers;
    QVector<OutputId> repaints;
    QVector<RecordedCommand> commands;

    void addObserver(IHostObserver* observer) override
    {
        if (observer && !observers.contains(observer)) {
            observers.push_back(observer);
        }
    }

    void removeObserver(IHostObserver* observer) override
    {
        if (observer) {
            observers.removeOne(observer);
        }
    }

    bool isWindowAlive(WindowId id) const override
    {
        return id.isValid() && windows.contains(id);
    }

    bool isOutputAlive(OutputId id) const override
    {
        return id.isValid() && outputMap.contains(id);
    }

    std::optional<WindowSnapshot> windowSnapshot(WindowId id) const override
    {
        const auto it = windows.constFind(id);
        if (it == windows.constEnd()) {
            return std::nullopt;
        }
        return *it;
    }

    std::optional<OutputSnapshot> outputSnapshot(OutputId id) const override
    {
        const auto it = outputMap.constFind(id);
        if (it == outputMap.constEnd()) {
            return std::nullopt;
        }
        return *it;
    }

    QVector<WindowId> stackingOrder() const override
    {
        QVector<WindowId> live;
        live.reserve(stack.size());
        for (const WindowId id : stack) {
            if (isWindowAlive(id)) {
                live.push_back(id);
            }
        }
        return live;
    }

    WindowId activeWindow() const override
    {
        return isWindowAlive(active) ? active : WindowId{};
    }

    QPointF cursorPosition() const override
    {
        return cursor;
    }

    QVector<OutputSnapshot> outputs() const override
    {
        QVector<OutputSnapshot> list;
        list.reserve(outputMap.size());
        for (const OutputSnapshot& out : outputMap) {
            list.push_back(out);
        }
        return list;
    }

    OutputId outputAt(const QPointF& point) const override
    {
        for (const OutputSnapshot& out : outputMap) {
            if (out.geometry.contains(point)) {
                return out.id;
            }
        }
        return {};
    }

    QString currentDesktop(OutputId /*outputId*/) const override
    {
        return desktop;
    }

    QString currentActivity() const override
    {
        return activity;
    }

    bool isShowingDesktop() const override
    {
        return showDesktop;
    }

    WindowId findWindowByStableId(const QString& stableId) const override
    {
        ++findWindowByStableIdCalls;
        if (forcedFindWindowResult.isValid()) {
            return forcedFindWindowResult;
        }
        return IHost::findWindowByStableId(stableId);
    }

    mutable int findWindowByStableIdCalls = 0;
    WindowId forcedFindWindowResult;

    void applyGeometry(WindowId id, const QRectF& geometry, GeometryApplyFlags flags) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        windows[id].pendingGeometry = geometry;
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("applyGeometry");
        cmd.window = id;
        cmd.rect = geometry;
        cmd.flags = flags;
        commands.push_back(cmd);
    }

    void moveToOutput(WindowId id, OutputId outputId) override
    {
        if (!isWindowAlive(id) || !isOutputAlive(outputId)) {
            return;
        }
        windows[id].outputId = outputId;
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("moveToOutput");
        cmd.window = id;
        cmd.output = outputId;
        commands.push_back(cmd);
    }

    void moveToDesktop(WindowId id, const QString& desktopId) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        windows[id].desktops = {desktopId};
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("moveToDesktop");
        cmd.window = id;
        cmd.text = desktopId;
        commands.push_back(cmd);
    }

    void setMaximized(WindowId id, bool horizontal, bool vertical) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("setMaximized");
        cmd.window = id;
        cmd.flagA = horizontal;
        cmd.flagB = vertical;
        commands.push_back(cmd);
    }

    void setFullscreen(WindowId id, bool fullscreen) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("setFullscreen");
        cmd.window = id;
        cmd.flagA = fullscreen;
        commands.push_back(cmd);
    }

    void setKeepAbove(WindowId id, bool keepAbove) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("setKeepAbove");
        cmd.window = id;
        cmd.flagA = keepAbove;
        commands.push_back(cmd);
    }

    void setKeepBelow(WindowId id, bool keepBelow) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("setKeepBelow");
        cmd.window = id;
        cmd.flagA = keepBelow;
        commands.push_back(cmd);
    }

    void setNoBorder(WindowId id, bool noBorder) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("setNoBorder");
        cmd.window = id;
        cmd.flagA = noBorder;
        commands.push_back(cmd);
    }

    void activateWindow(WindowId id) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        active = id;
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("activateWindow");
        cmd.window = id;
        commands.push_back(cmd);
    }

    void raiseWindow(WindowId id) override
    {
        if (!isWindowAlive(id)) {
            return;
        }
        stack.removeOne(id);
        stack.push_back(id);
        RecordedCommand cmd;
        cmd.kind = QStringLiteral("raiseWindow");
        cmd.window = id;
        commands.push_back(cmd);
    }

    std::int64_t monotonicMs() const override
    {
        return nowMs;
    }

    TimerToken scheduleOutputTimer(OutputId outputId, int delayMs) override
    {
        if (!isOutputAlive(outputId)) {
            return {};
        }
        const TimerToken token{nextTimerValue++};
        const int clampedDelay = delayMs <= 0 ? 0 : delayMs;
        pendingTimers.insert(token, ScheduledTimer{outputId, clampedDelay});
        return token;
    }

    void cancelOutputTimer(TimerToken token) override
    {
        pendingTimers.remove(token);
    }

    void requestRepaint(OutputId outputId) override
    {
        if (outputId.isValid() && !isOutputAlive(outputId)) {
            return;
        }
        repaints.push_back(outputId);
    }

    void removeOutput(OutputId outputId)
    {
        outputMap.remove(outputId);
        for (auto it = pendingTimers.begin(); it != pendingTimers.end();) {
            if (it->output == outputId) {
                it = pendingTimers.erase(it);
            } else {
                ++it;
            }
        }
        notifyObservers([](IHostObserver* obs) {
            obs->onOutputsChanged();
        });
    }

    void setCurrentActivity(const QString& activityId)
    {
        activity = activityId;
        notifyObservers([&activityId](IHostObserver* obs) {
            obs->onCurrentActivityChanged(activityId);
        });
    }

    void fireTimer(TimerToken token)
    {
        const auto it = pendingTimers.find(token);
        if (it == pendingTimers.end()) {
            return;
        }
        const OutputId out = it->output;
        pendingTimers.erase(it);
        notifyObservers([out, token](IHostObserver* obs) {
            obs->onOutputTimerFired(out, token);
        });
    }

    void closeWindow(WindowId id)
    {
        windows.remove(id);
        stack.removeOne(id);
        if (active == id) {
            active = {};
        }
        notifyObservers([id](IHostObserver* obs) {
            obs->onWindowClosed(id);
        });
    }

private:
    template<typename Fn>
    void notifyObservers(Fn&& fn)
    {
        const QVector<IHostObserver*> snapshot = observers;
        for (IHostObserver* obs : snapshot) {
            if (observers.contains(obs)) {
                fn(obs);
            }
        }
    }
};

} // namespace TestIHostSupport

class TestIHost : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void generationalIdPackingAndHashing()
    {
        const WindowId invalid{};
        QVERIFY(!invalid.isValid());
        QVERIFY(!static_cast<bool>(invalid));

        const OutputId invalidOut{};
        QVERIFY(!invalidOut.isValid());
        QVERIFY(!static_cast<bool>(invalidOut));

        const TimerToken invalidToken{};
        QVERIFY(!invalidToken.isValid());
        QVERIFY(!static_cast<bool>(invalidToken));

        const WindowId w1 = WindowId::pack(7, 1);
        const WindowId w2 = WindowId::pack(7, 2);
        const WindowId wMax = WindowId::pack(0xFFFFFFFFu, 0xFFFFFFFFu);
        QVERIFY(w1.isValid());
        QVERIFY(static_cast<bool>(w1));
        QCOMPARE(w1.slotIndex(), 7u);
        QCOMPARE(w1.generation(), 1u);
        QCOMPARE(w2.slotIndex(), 7u);
        QCOMPARE(w2.generation(), 2u);
        QCOMPARE(wMax.slotIndex(), 0xFFFFFFFFu);
        QCOMPARE(wMax.generation(), 0xFFFFFFFFu);
        QVERIFY(w1 != w2);
        QVERIFY(w1 < w2);

        const OutputId o1 = OutputId::pack(2, 3);
        const OutputId oMax = OutputId::pack(0xFFFFFFFFu, 0xFFFFFFFFu);
        QVERIFY(o1.isValid());
        QCOMPARE(o1.slotIndex(), 2u);
        QCOMPARE(o1.generation(), 3u);
        QCOMPARE(oMax.slotIndex(), 0xFFFFFFFFu);
        QCOMPARE(oMax.generation(), 0xFFFFFFFFu);
        QVERIFY(o1 < oMax);

        const TimerToken t1{1};
        const TimerToken t2{2};
        QVERIFY(t1.isValid());
        QVERIFY(static_cast<bool>(t1));
        QVERIFY(t1 != t2);
        QVERIFY(t1 < t2);

        QHash<WindowId, int> qWinMap;
        qWinMap.insert(w1, 10);
        qWinMap.insert(w2, 20);
        QCOMPARE(qWinMap.value(w1), 10);
        QCOMPARE(qWinMap.value(w2), 20);

        std::unordered_map<WindowId, int> stdWinMap;
        stdWinMap.emplace(w1, 11);
        stdWinMap.emplace(wMax, 99);
        QCOMPARE(stdWinMap.at(w1), 11);
        QCOMPARE(stdWinMap.at(wMax), 99);

        QHash<OutputId, int> qOutMap;
        qOutMap.insert(o1, 30);
        QCOMPARE(qOutMap.value(o1), 30);

        std::unordered_map<OutputId, int> stdOutMap;
        stdOutMap.emplace(o1, 42);
        QCOMPARE(stdOutMap.at(o1), 42);

        QHash<TimerToken, int> qTimerMap;
        qTimerMap.insert(t1, 100);
        qTimerMap.insert(t2, 200);
        QCOMPARE(qTimerMap.value(t1), 100);
        QCOMPARE(qTimerMap.value(t2), 200);

        std::unordered_map<TimerToken, int> stdTimerMap;
        stdTimerMap.emplace(t1, 300);
        QCOMPARE(stdTimerMap.at(t1), 300);
    }

    void bitmaskFlagsAndSnapshotValues()
    {
        WindowSnapshot snap;
        QVERIFY(!snap.isValid());

        OutputSnapshot outSnap;
        QVERIFY(!outSnap.isValid());
        outSnap.id = OutputId::pack(0, 1);
        outSnap.refreshRateMilliHz = 144000;
        QVERIFY(outSnap.isValid());
        QCOMPARE(outSnap.refreshRateMilliHz, 144000);

        snap.id = WindowId::pack(1, 1);
        snap.outputId = outSnap.id;
        snap.protocol = ClientProtocol::Wayland;
        snap.role = WindowRoleFlags::Normal;
        snap.role |= WindowRoleFlags::Transient;
        snap.state = WindowStateFlags::Maximized | WindowStateFlags::KeepAbove;
        snap.state |= WindowStateFlags::HasServerDecoration;
        snap.frameGeometry = QRectF(0, 0, 960, 1080);
        snap.pendingGeometry = QRectF(960, 0, 960, 1080);

        QVERIFY(snap.isValid());
        QVERIFY(hasRole(snap.role, WindowRoleFlags::Normal));
        QVERIFY(hasRole(snap.role, WindowRoleFlags::Transient));
        QVERIFY(!hasRole(snap.role, WindowRoleFlags::Dialog));
        QVERIFY(!hasRole(snap.role, WindowRoleFlags::None));

        snap.role &= ~WindowRoleFlags::Transient;
        QVERIFY(!hasRole(snap.role, WindowRoleFlags::Transient));
        snap.role ^= WindowRoleFlags::Modal;
        QVERIFY(hasRole(snap.role, WindowRoleFlags::Modal));
        snap.role = snap.role ^ WindowRoleFlags::Modal;
        QVERIFY(!hasRole(snap.role, WindowRoleFlags::Modal));

        QVERIFY(hasState(snap.state, WindowStateFlags::Maximized));
        QVERIFY(hasState(snap.state, WindowStateFlags::MaximizedHorizontal));
        QVERIFY(hasState(snap.state, WindowStateFlags::KeepAbove));
        QVERIFY(!hasState(snap.state, WindowStateFlags::Minimized));
        QVERIFY(!hasState(snap.state, WindowStateFlags::None));
        QVERIFY(hasAnyState(snap.state, WindowStateFlags::Minimized | WindowStateFlags::KeepAbove));
        QVERIFY(!hasAnyState(snap.state, WindowStateFlags::Minimized | WindowStateFlags::Fullscreen));

        snap.state &= ~WindowStateFlags::KeepAbove;
        QVERIFY(!hasState(snap.state, WindowStateFlags::KeepAbove));

        GeometryApplyFlags applyFlags = GeometryApplyFlags::SkipAnimation;
        applyFlags |= GeometryApplyFlags::Interactive;
        QVERIFY(hasFlag(applyFlags, GeometryApplyFlags::SkipAnimation));
        QVERIFY(hasFlag(applyFlags, GeometryApplyFlags::Interactive));
        QVERIFY(hasFlag(applyFlags, GeometryApplyFlags::SkipAnimation | GeometryApplyFlags::Interactive));
        QVERIFY(!hasFlag(applyFlags, GeometryApplyFlags::None));
        applyFlags &= ~GeometryApplyFlags::Interactive;
        QVERIFY(!hasFlag(applyFlags, GeometryApplyFlags::Interactive));

        MoveResizeEdge edges = MoveResizeEdge::Left;
        edges |= MoveResizeEdge::Top;
        QVERIFY(hasEdge(edges, MoveResizeEdge::Left));
        QVERIFY(hasEdge(edges, MoveResizeEdge::Left | MoveResizeEdge::Top));
        QVERIFY(!hasEdge(edges, MoveResizeEdge::Right));
        QVERIFY(!hasEdge(edges, MoveResizeEdge::None));
        QVERIFY(hasAnyEdge(edges, MoveResizeEdge::Right | MoveResizeEdge::Top));
        QVERIFY(!hasAnyEdge(edges, MoveResizeEdge::Right | MoveResizeEdge::Bottom));
        edges &= ~MoveResizeEdge::Top;
        QVERIFY(!hasEdge(edges, MoveResizeEdge::Top));

        WindowChangeFlags changes = WindowChangeFlags::Geometry;
        changes |= WindowChangeFlags::Output;
        QVERIFY(hasChange(changes, WindowChangeFlags::Geometry));
        QVERIFY(hasChange(changes, WindowChangeFlags::Geometry | WindowChangeFlags::Output));
        QVERIFY(!hasChange(changes, WindowChangeFlags::Activity));
        QVERIFY(!hasChange(changes, WindowChangeFlags::None));
        QVERIFY(hasAnyChange(changes, WindowChangeFlags::Activity | WindowChangeFlags::Output));
        QVERIFY(!hasAnyChange(changes, WindowChangeFlags::Activity | WindowChangeFlags::Desktop));
        changes &= ~WindowChangeFlags::Output;
        QVERIFY(!hasChange(changes, WindowChangeFlags::Output));
    }

    void defaultObserverNoOpsAndPolymorphicDispatch()
    {
        IHostObserver defaultObserver;
        IHostObserver& obsRef = defaultObserver;
        const WindowId w = WindowId::pack(1, 1);
        const OutputId o = OutputId::pack(0, 1);
        const TimerToken t{1};

        obsRef.onWindowAdded(w);
        obsRef.onWindowClosed(w);
        obsRef.onWindowChanged(w, WindowChangeFlags::Geometry);
        obsRef.onWindowMoveResizeStarted(w, true, MoveResizeEdge::Right);
        obsRef.onWindowMoveResizeEnded(w, true);
        obsRef.onOutputsChanged();
        obsRef.onCurrentDesktopChanged(QStringLiteral("desktop-1"), o);
        obsRef.onCurrentActivityChanged(QStringLiteral("activity-1"));
        obsRef.onShowDesktopChanged(true);
        obsRef.onOutputTimerFired(o, t);

        TestIHostSupport::MockHost concreteHost;
        IHost& host = concreteHost;
        TestIHostSupport::MockObserver obs;
        host.addObserver(nullptr);
        host.addObserver(&obs);
        host.addObserver(&obs);
        QCOMPARE(concreteHost.observers.size(), 1);

        QCOMPARE(host.currentDesktop(OutputId{}), QStringLiteral("desktop-1"));
        QCOMPARE(host.currentActivity(), QStringLiteral("activity-1"));

        concreteHost.setCurrentActivity(QStringLiteral("activity-2"));
        QCOMPARE(host.currentActivity(), QStringLiteral("activity-2"));
        QCOMPARE(obs.lastActivity, QStringLiteral("activity-2"));

        host.removeObserver(nullptr);
        host.removeObserver(&obs);
        QCOMPARE(concreteHost.observers.size(), 0);
    }

    void livenessBatchSnapshotsAndStaleSafety()
    {
        TestIHostSupport::MockHost concreteHost;
        IHost& host = concreteHost;
        TestIHostSupport::MockObserver obs;
        host.addObserver(&obs);

        const OutputId out1 = OutputId::pack(0, 1);
        OutputSnapshot outSnap;
        outSnap.id = out1;
        outSnap.geometry = QRectF(0, 0, 1920, 1080);
        outSnap.workArea = QRectF(0, 0, 1920, 1040);
        outSnap.scale = 2.0;
        outSnap.pixelSize = QSize(3840, 2160);
        outSnap.screenId = QStringLiteral("DP-1");
        outSnap.name = QStringLiteral("DP-1");
        concreteHost.outputMap.insert(out1, outSnap);

        const WindowId w1 = WindowId::pack(0, 1);
        const WindowId w2 = WindowId::pack(1, 1);
        const WindowId stale = WindowId::pack(0, 99);

        WindowSnapshot s1;
        s1.id = w1;
        s1.outputId = out1;
        s1.stableId = QStringLiteral("term|1");
        WindowSnapshot s2;
        s2.id = w2;
        s2.outputId = out1;
        s2.stableId = QStringLiteral("browser|1");

        concreteHost.windows.insert(w1, s1);
        concreteHost.windows.insert(w2, s2);
        concreteHost.stack = {w1, w2};

        QVERIFY(host.isWindowAlive(w1));
        QVERIFY(!host.isWindowAlive(stale));
        QCOMPARE(host.outputAt(QPointF(500, 500)), out1);
        QVERIFY(!host.outputAt(QPointF(5000, 5000)).isValid());

        // Batch fill skips stale IDs and reuses caller-owned vector capacity.
        const std::array<WindowId, 3> queryIds{w1, stale, w2};
        QVector<WindowSnapshot> batch;
        batch.reserve(8);
        const qsizetype initialCapacity = batch.capacity();
        host.fillWindowSnapshots(queryIds, batch);
        QCOMPARE(batch.size(), 2);
        QCOMPARE(batch[0].id, w1);
        QCOMPARE(batch[1].id, w2);
        QCOMPARE(batch.capacity(), initialCapacity);

        // Reusing a populated buffer clears previous entries while keeping capacity.
        const std::array<WindowId, 1> smallerQuery{w2};
        host.fillWindowSnapshots(smallerQuery, batch);
        QCOMPARE(batch.size(), 1);
        QCOMPARE(batch[0].id, w2);
        QCOMPARE(batch.capacity(), initialCapacity);

        // Empty and all-stale spans clear the buffer to empty.
        host.fillWindowSnapshots(std::span<const WindowId>{}, batch);
        QVERIFY(batch.isEmpty());
        QCOMPARE(batch.capacity(), initialCapacity);

        const std::array<WindowId, 2> allStale{stale, WindowId{}};
        host.fillWindowSnapshots(allStale, batch);
        QVERIFY(batch.isEmpty());

        // Unreserved buffer grows capacity to accommodate the requested span.
        QVector<WindowSnapshot> unreserved;
        QCOMPARE(unreserved.capacity(), 0);
        host.fillWindowSnapshots(queryIds, unreserved);
        QCOMPARE(unreserved.size(), 2);
        QVERIFY(unreserved.capacity() >= 3);

        // Commands on stale handles are safe no-ops.
        host.applyGeometry(stale, QRectF(10, 10, 100, 100), GeometryApplyFlags::SkipAnimation);
        QCOMPARE(concreteHost.commands.size(), 0);

        // Commands on live handles record and mutate cleanly.
        host.applyGeometry(w1, QRectF(0, 0, 960, 1040), GeometryApplyFlags::SkipAnimation);
        QCOMPARE(concreteHost.commands.size(), 1);
        QCOMPARE(concreteHost.commands[0].kind, QStringLiteral("applyGeometry"));
        QVERIFY(hasFlag(concreteHost.commands[0].flags, GeometryApplyFlags::SkipAnimation));

        // Re-entrant observer removal skips the removed observer during dispatch.
        TestIHostSupport::ReentrantRemovingObserver remover;
        remover.host = &host;
        remover.targetToRemove = &obs;
        host.removeObserver(&obs);
        host.addObserver(&remover);
        host.addObserver(&obs);

        concreteHost.closeWindow(w1);
        QVERIFY(!host.isWindowAlive(w1));
        QVERIFY(!host.windowSnapshot(w1).has_value());
        QCOMPARE(remover.closedCount, 1);
        QCOMPARE(obs.closed.size(), 0);

        host.removeObserver(&remover);
    }

    void perOutputTimersAndCancellation()
    {
        TestIHostSupport::MockHost concreteHost;
        IHost& host = concreteHost;
        TestIHostSupport::MockObserver obs;
        host.addObserver(&obs);

        const OutputId out1 = OutputId::pack(0, 1);
        const OutputId staleOut = OutputId::pack(9, 1);

        // Scheduling on an invalid or dead output returns an invalid token.
        QVERIFY(!host.scheduleOutputTimer(OutputId{}, 16).isValid());
        QVERIFY(!host.scheduleOutputTimer(staleOut, 16).isValid());

        OutputSnapshot outSnap;
        outSnap.id = out1;
        outSnap.geometry = QRectF(0, 0, 1920, 1080);
        concreteHost.outputMap.insert(out1, outSnap);

        const TimerToken t1 = host.scheduleOutputTimer(out1, 16);
        const TimerToken t2 = host.scheduleOutputTimer(out1, -5);
        QVERIFY(t1.isValid());
        QVERIFY(t2.isValid());
        QVERIFY(t1 != t2);
        QCOMPARE(concreteHost.pendingTimers.value(t2).delayMs, 0);

        host.cancelOutputTimer(t1);
        concreteHost.fireTimer(t1);
        QCOMPARE(obs.timersFired.size(), 0);

        concreteHost.fireTimer(t2);
        QCOMPARE(obs.timersFired.size(), 1);
        QCOMPARE(obs.timersFired[0].first, out1);
        QCOMPARE(obs.timersFired[0].second, t2);

        host.requestRepaint(out1);
        QCOMPARE(concreteHost.repaints.size(), 1);
        QCOMPARE(concreteHost.repaints[0], out1);

        // Removing an output cancels its pending timers automatically.
        const TimerToken t3 = host.scheduleOutputTimer(out1, 50);
        QVERIFY(t3.isValid());
        concreteHost.removeOutput(out1);
        QCOMPARE(obs.outputsChangedCount, 1);
        concreteHost.fireTimer(t3);
        QCOMPARE(obs.timersFired.size(), 1);

        // Stale output repaint is a no-op; invalid OutputId{} repaints all outputs.
        host.requestRepaint(out1);
        QCOMPARE(concreteHost.repaints.size(), 1);
        host.requestRepaint(OutputId{});
        QCOMPARE(concreteHost.repaints.size(), 2);
        QVERIFY(!concreteHost.repaints[1].isValid());

        host.removeObserver(&obs);
    }

    void testFindWindowByStableIdAndRawGeometryFlag()
    {
        QVERIFY(hasFlag(GeometryApplyFlags::Raw | GeometryApplyFlags::SkipAnimation, GeometryApplyFlags::Raw));
        QVERIFY(
            hasFlag(GeometryApplyFlags::Raw | GeometryApplyFlags::SkipAnimation, GeometryApplyFlags::SkipAnimation));
        QVERIFY(!hasFlag(GeometryApplyFlags::SkipAnimation, GeometryApplyFlags::Raw));

        TestIHostSupport::MockHost concreteHost;
        IHost& host = concreteHost;

        const WindowId w1 = WindowId::pack(1, 1);
        const WindowId w2 = WindowId::pack(2, 1);
        WindowSnapshot s1;
        s1.id = w1;
        s1.stableId = QStringLiteral("app|1");
        s1.frameGeometry = QRectF(0, 0, 800, 600);
        s1.pendingGeometry = QRectF(10, 20, 640, 480);
        s1.state = WindowStateFlags::HasServerDecoration | WindowStateFlags::UserCanSetNoBorder;
        concreteHost.windows.insert(w1, s1);
        concreteHost.stack.push_back(w1);

        WindowSnapshot s2;
        s2.id = w2;
        s2.stableId = QStringLiteral("app|2");
        s2.frameGeometry = QRectF(50, 50, 400, 300);
        concreteHost.windows.insert(w2, s2);
        concreteHost.stack.push_back(w2);

        QCOMPARE(host.findWindowByStableId(QStringLiteral("app|1")), w1);
        QCOMPARE(host.findWindowByStableId(QStringLiteral("app|2")), w2);
        QVERIFY(!host.findWindowByStableId(QStringLiteral("app|missing")).isValid());
        QVERIFY(!host.findWindowByStableId(QString()).isValid());

        DecorationManager mgr(host);
        mgr.setRuleOverride(QStringLiteral("app|1"), true);
        QCOMPARE(concreteHost.commands.size(), 2);
        QCOMPARE(concreteHost.commands[0].kind, QStringLiteral("setNoBorder"));
        QCOMPARE(concreteHost.commands[0].flagA, true);
        QCOMPARE(concreteHost.commands[1].kind, QStringLiteral("applyGeometry"));
        QCOMPARE(concreteHost.commands[1].rect, QRectF(10, 20, 640, 480));
        QVERIFY(hasFlag(concreteHost.commands[1].flags, GeometryApplyFlags::Raw));
        QVERIFY(hasFlag(concreteHost.commands[1].flags, GeometryApplyFlags::SkipAnimation));

        concreteHost.commands.clear();
        mgr.setRuleOverride(QStringLiteral("app|1"), std::nullopt);
        QCOMPARE(concreteHost.commands.size(), 1);
        QCOMPARE(concreteHost.commands[0].kind, QStringLiteral("setNoBorder"));
        QCOMPARE(concreteHost.commands[0].flagA, false);

        // Verify DecorationManager dispatches through findWindowByStableId()
        // and rejects a snapshot whose stableId does not match the lookup key.
        TestIHostSupport::MockHost lookupHost;
        lookupHost.windows.insert(w1, s1);
        lookupHost.windows.insert(w2, s2);
        lookupHost.stack = {w1, w2};
        lookupHost.forcedFindWindowResult = w2; // points to app|2 when asked for app|1

        DecorationManager guardMgr(lookupHost);
        guardMgr.setRuleOverride(QStringLiteral("app|1"), true);
        QVERIFY(lookupHost.findWindowByStableIdCalls > 0);
        QVERIFY(lookupHost.commands.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestIHost)
#include "test_ihost.moc"
