// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorCompositor/MinimizeFloatMarks.h>
#include <PhosphorCompositor/PlacementScreenChangeHandler.h>
#include <PhosphorCompositor/PlacementSnapAssistHandler.h>
#include <PhosphorCompositor/PlacementSnapHandler.h>
#include <PhosphorCompositor/PlacementTilingHandler.h>
#include <PhosphorCompositor/PlacementTilingPlan.h>
#include <PhosphorCompositor/ScrollDecisions.h>
#include <PhosphorCompositor/StackDecisions.h>
#include <PhosphorCompositor/TriggerParser.h>
#include <PhosphorCompositor/WindowContextEdge.h>

#include <QHash>
#include <QSet>
#include <QString>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

using namespace PhosphorCompositor;

namespace {

class BenchHost final : public IHost
{
public:
    QVector<OutputSnapshot> outputList;
    QVector<WindowId> order;
    QHash<WindowId, WindowSnapshot> windows;
    QHash<QString, WindowId> byStable;
    WindowId active;
    QPointF cursor;
    QHash<OutputId, QString> desktops;
    QString activity;
    bool showingDesktop = false;

    void addObserver(IHostObserver*) override
    {
    }
    void removeObserver(IHostObserver*) override
    {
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

    std::optional<WindowSnapshot> windowSnapshot(WindowId id) const override
    {
        const auto it = windows.constFind(id);
        return it == windows.constEnd() ? std::nullopt : std::optional<WindowSnapshot>(it.value());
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

    WindowId findWindowByStableId(const QString& stableId) const override
    {
        return byStable.value(stableId);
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
    void activateWindow(WindowId id) override
    {
        active = id;
    }
    void raiseWindow(WindowId) override
    {
    }

    std::int64_t monotonicMs() const override
    {
        return 1000;
    }
    TimerToken scheduleOutputTimer(OutputId, int) override
    {
        return TimerToken{1};
    }
    void cancelOutputTimer(TimerToken) override
    {
    }
    void requestRepaint(OutputId) override
    {
    }
};

class NoopTransport final : public IPlacementTransport
{
public:
    void callAsync(QObject*, const QString&, const QString&, const QVariantList&, ReplyCallback, int) override
    {
    }
    void callFireAndForget(QObject*, const QString&, const QString&, const QVariantList&, const QString&) override
    {
    }
    void sendOneWay(const QString&, const QString&, const QVariantList&) override
    {
    }
    bool connectSignal(const QString&, const QString&, QObject*, const char*) override
    {
        return true;
    }
    void disconnectSignal(const QString&, const QString&, QObject*, const char*) override
    {
    }
    void loadSettingAsync(QObject*, const QString&, std::function<void(const QVariant&)>) override
    {
    }
};

void populateHost32(BenchHost& host)
{
    const OutputId out0 = OutputId::pack(0, 1);
    const OutputId out1 = OutputId::pack(1, 1);

    OutputSnapshot o0;
    o0.id = out0;
    o0.geometry = QRectF(0, 0, 2560, 1440);
    o0.workArea = o0.geometry;
    o0.scale = 1.0;
    o0.screenId = QStringLiteral("DP-1/vs:0");
    o0.name = QStringLiteral("DP-1");
    host.outputList.append(o0);

    OutputSnapshot o1;
    o1.id = out1;
    o1.geometry = QRectF(2560, 0, 2560, 1440);
    o1.workArea = o1.geometry;
    o1.scale = 1.0;
    o1.screenId = QStringLiteral("DP-2/vs:0");
    o1.name = QStringLiteral("DP-2");
    host.outputList.append(o1);

    host.desktops.insert(out0, QStringLiteral("desk-1"));
    host.desktops.insert(out1, QStringLiteral("desk-1"));
    host.activity = QStringLiteral("act-1");

    for (int i = 0; i < 32; ++i) {
        const WindowId wid = WindowId::pack(static_cast<std::uint32_t>(i), 1);
        WindowSnapshot snap;
        snap.id = wid;
        snap.outputId = (i < 24) ? out0 : out1;
        snap.frameGeometry = QRectF((i % 8) * 300.0, (i / 8) * 300.0, 280.0, 280.0);
        snap.pendingGeometry = snap.frameGeometry;
        snap.role = WindowRoleFlags::Normal;
        snap.stableId = QStringLiteral("org.example.app%1|uuid-%2").arg(i % 8).arg(i);
        snap.appId = QStringLiteral("org.example.app%1").arg(i % 8);
        snap.windowClass = snap.appId;
        snap.caption = QStringLiteral("Window %1").arg(i);
        snap.screenId = (i < 24) ? QStringLiteral("DP-1/vs:0") : QStringLiteral("DP-2/vs:0");
        snap.desktops = {QStringLiteral("desk-1")};
        snap.activities = {QStringLiteral("act-1")};
        host.order.append(wid);
        host.windows.insert(wid, snap);
        host.byStable.insert(snap.stableId, wid);
    }
    host.active = host.order.last();
}

} // namespace

class TestCompositorBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void tiling_handleCursorMoved_32win()
    {
        BenchHost host;
        populateHost32(host);
        NoopTransport transport;
        PlacementTilingHandler handler(&host, &transport);
        handler.setFocusFollowsMouse(true);
        handler.setManagedScreens({QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")});
        for (const WindowId wid : host.order) {
            const auto& snap = host.windows[wid];
            handler.markWindowTiled(snap.screenId, snap.stableId);
        }

        // Point inside window 0 (bottom of stacking order) so walk scans all 31 above it.
        const QPointF pos(50.0, 50.0);
        const QString screenId = QStringLiteral("DP-1/vs:0");
        const WindowId w0 = host.order.first();
        const WindowId w31 = host.order.last();

        QBENCHMARK {
            host.active = w31;
            const WindowId activated = handler.handleCursorMoved(pos, screenId);
            Q_UNUSED(activated);
            host.active = w0;
        }
    }

    void snap_handleCursorMoved_32win()
    {
        BenchHost host;
        populateHost32(host);
        NoopTransport transport;
        PlacementSnapHandler handler(&host, &transport);
        handler.setFocusFollowsMouse(true);
        QSet<QString> snapped;
        for (const WindowId wid : host.order) {
            snapped.insert(host.windows[wid].stableId);
        }
        handler.setSnappedWindowPredicate([&snapped](const QString& id) {
            return snapped.contains(id);
        });

        const QPointF pos(50.0, 50.0);
        const QString screenId = QStringLiteral("DP-1/vs:0");
        const WindowId w31 = host.order.last();

        QBENCHMARK {
            host.active = w31;
            const WindowId activated = handler.handleCursorMoved(pos, screenId);
            Q_UNUSED(activated);
        }
    }

    void tiling_commitPlannedMembership_32win_steady()
    {
        BenchHost host;
        populateHost32(host);
        NoopTransport transport;
        PlacementTilingHandler handler(&host, &transport);
        handler.setManagedScreens({QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")});

        TilingBatchPlan plan;
        for (const WindowId wid : host.order) {
            const auto& snap = host.windows[wid];
            handler.markWindowTiled(snap.screenId, snap.stableId);
            plan.tiledByScreen[snap.screenId].insert(snap.stableId);
        }

        QBENCHMARK {
            const auto untiled = handler.commitPlannedMembership(plan);
            Q_UNUSED(untiled);
        }
    }

    void tiling_planBatch_32win_suffixFallback()
    {
        BenchHost host;
        populateHost32(host);
        PhosphorProtocol::TileRequestList requests;
        requests.reserve(32);
        for (int i = 0; i < 32; ++i) {
            PhosphorProtocol::TileRequestEntry req;
            // Rebranded appId forces suffix fallback resolution.
            req.windowId = QStringLiteral("org.rebranded.app%1|uuid-%2").arg(i % 8).arg(i);
            req.screenId = (i < 24) ? QStringLiteral("DP-1/vs:0") : QStringLiteral("DP-2/vs:0");
            req.x = (i % 8) * 300;
            req.y = (i / 8) * 300;
            req.width = 280;
            req.height = 280;
            requests.append(req);
        }

        QBENCHMARK {
            const TilingBatchPlan plan = TilingBatchPlanner::planBatch(&host, requests);
            Q_UNUSED(plan);
        }
    }

    void snapAssist_buildCandidates_32win()
    {
        BenchHost host;
        populateHost32(host);
        NoopTransport transport;
        PlacementSnapAssistHandler handler(&host, &transport);
        handler.setHandleResolver([](const WindowSnapshot& snap) {
            return snap.stableId;
        });

        QSet<QString> snapped;
        for (int i = 0; i < 8; ++i) {
            snapped.insert(host.windows[host.order.at(i)].stableId);
        }
        const QString excludeId = host.windows[host.order.at(0)].stableId;
        const QString screenId = QStringLiteral("DP-1/vs:0");

        QBENCHMARK {
            const auto candidates = handler.buildCandidates(excludeId, screenId, snapped);
            Q_UNUSED(candidates);
        }
    }

    void screenChange_buildSettleRows_32win()
    {
        BenchHost host;
        populateHost32(host);
        NoopTransport transport;
        PlacementScreenChangeHandler handler(&host, &transport);
        handler.captureEvacuees(OutputId::pack(0, 1), QStringLiteral("DP-1/vs:0"));
        for (int i = 0; i < 16; ++i) {
            handler.deferCrossing(host.order.at(i), QStringLiteral("DP-2/vs:0"));
        }

        QBENCHMARK {
            QHash<QString, QString> sources;
            const auto rows = handler.buildSettleRows(&sources);
            Q_UNUSED(rows);
        }
    }

    void triggerParser_parseTriggers_variantList()
    {
        QVariantList list;
        for (int i = 0; i < 8; ++i) {
            QVariantMap m;
            m.insert(QStringLiteral("modifier"), (i % 12) + 1);
            m.insert(QStringLiteral("mouseButton"), i & 1);
            list.append(m);
        }
        const QVariant v = list;
        const QString modKey = QStringLiteral("modifier");
        const QString btnKey = QStringLiteral("mouseButton");

        QBENCHMARK {
            const auto triggers = TriggerParser::parseTriggers(v, modKey, btnKey);
            Q_UNUSED(triggers);
        }
    }

    void windowContextEdge_classify_64()
    {
        const WindowContextEdge::IdSet prev{QStringLiteral("d1"), QStringLiteral("d2"), QStringLiteral("d3")};
        const WindowContextEdge::IdSet curr{QStringLiteral("d2"), QStringLiteral("d4")};
        const QString inView = QStringLiteral("d2");

        QBENCHMARK {
            int hits = 0;
            for (int i = 0; i < 64; ++i) {
                const auto e = WindowContextEdge::classify(prev, true, curr, inView, true);
                hits += e.leftAnId ? 1 : 0;
            }
            Q_UNUSED(hits);
        }
    }

    void minimizeFloatMarks_peersChanged_64()
    {
        MinimizeFloatMarks marks;
        QSet<QString> screenSet;
        for (int i = 0; i < 16; ++i) {
            screenSet.insert(QStringLiteral("org.example.app|uuid-%1").arg(i));
        }
        const QString self = QStringLiteral("org.example.app|uuid-0");
        marks.recordPeers(self, screenSet);

        QBENCHMARK {
            int changed = 0;
            for (int i = 0; i < 64; ++i) {
                changed += marks.peersChanged(self, screenSet) ? 1 : 0;
            }
            Q_UNUSED(changed);
        }
    }

    void scrollDecisions_engineFlipScreens_64()
    {
        const QSet<QString> oldSet{QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")};
        const QSet<QString> newSet{QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-3/vs:0")};
        const QSet<QString> managed{QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0"),
                                    QStringLiteral("DP-3/vs:0")};
        const QSet<QString> leaving{QStringLiteral("DP-2/vs:0")};

        QBENCHMARK {
            qsizetype total = 0;
            for (int i = 0; i < 64; ++i) {
                total += ScrollDecisions::engineFlipScreens(oldSet, newSet, managed, false, leaving).size();
            }
            Q_UNUSED(total);
        }
    }

    void stackDecisions_overlapRaiseSequence_16()
    {
        QList<int> stacking;
        for (int i = 0; i < 16; ++i) {
            stacking.append(i);
        }
        const QList<QList<int>> groups{{2, 7, 11}, {1, 5}, {9, 14, 15}, {3, 8}};

        QBENCHMARK {
            const auto seq = StackDecisions::overlapRaiseSequence(stacking, groups);
            Q_UNUSED(seq);
        }
    }
};

QTEST_GUILESS_MAIN(TestCompositorBenchmark)
#include "test_compositor_benchmark.moc"
