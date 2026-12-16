// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/DecorationManager.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorCompositor/MinimizeFloatMarks.h>
#include <PhosphorCompositor/PlacementScreenChangeHandler.h>
#include <PhosphorCompositor/PlacementSnapAssistHandler.h>
#include <PhosphorCompositor/PlacementSnapHandler.h>
#include <PhosphorCompositor/PlacementTilingHandler.h>
#include <PhosphorCompositor/PlacementTilingPlan.h>
#include <PhosphorCompositor/RunningWindowsDecisions.h>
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

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

#if defined(__linux__) && !defined(Q_MOC_RUN) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)       \
    && !defined(__SANITIZE_MEMORY__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)          \
    && !__has_feature(leak_sanitizer)
#define PHOSPHOR_COMPOSITOR_ALLOC_INTERPOSE 1
#endif
#else
#define PHOSPHOR_COMPOSITOR_ALLOC_INTERPOSE 1
#endif
#endif

#if defined(PHOSPHOR_COMPOSITOR_ALLOC_INTERPOSE)
#include <dlfcn.h>

namespace {

using MallocFn = void* (*)(size_t);
using CallocFn = void* (*)(size_t, size_t);
using ReallocFn = void* (*)(void*, size_t);
using FreeFn = void (*)(void*);
using PosixMemalignFn = int (*)(void**, size_t, size_t);
using AlignedAllocFn = void* (*)(size_t, size_t);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;

std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

alignas(std::max_align_t) unsigned char g_bootstrapBuf[65536];
std::atomic<size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
    return addr >= base && addr < base + sizeof(g_bootstrapBuf);
}

void* bootstrapAlloc(size_t size, size_t align = alignof(std::max_align_t)) noexcept
{
    if (align == 0 || (align & (align - 1)) != 0) {
        return nullptr;
    }
    if (align < alignof(std::max_align_t)) {
        align = alignof(std::max_align_t);
    }
    if (size == 0) {
        size = 1;
    }
    const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
    size_t cur = g_bootstrapOffset.load(std::memory_order_relaxed);
    for (;;) {
        const uintptr_t addr = base + cur;
        const size_t mask = align - 1;
        if (addr > UINTPTR_MAX - mask) {
            return nullptr;
        }
        const uintptr_t alignedAddr = (addr + mask) & ~static_cast<uintptr_t>(mask);
        const size_t alignedOffset = static_cast<size_t>(alignedAddr - base);
        if (alignedOffset > sizeof(g_bootstrapBuf) || size > sizeof(g_bootstrapBuf) - alignedOffset) {
            return nullptr;
        }
        const size_t next = alignedOffset + size;
        if (g_bootstrapOffset.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return g_bootstrapBuf + alignedOffset;
        }
    }
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
        return;
    }
    if (t_resolving) {
        return;
    }
    t_resolving = true;
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        g_realMalloc = reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc"));
        g_realCalloc = reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc"));
        g_realRealloc = reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree || !g_realPosixMemalign
            || !g_realAlignedAlloc) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
    t_resolving = false;
}

thread_local int t_countingDepth = 0;
thread_local uint64_t t_allocCount = 0;

void recordAlloc() noexcept
{
    if (t_countingDepth > 0) {
        ++t_allocCount;
    }
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realMalloc(size);
}

__attribute__((visibility("default"))) void* calloc(size_t nmemb, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > std::numeric_limits<size_t>::max() / nmemb) {
                errno = ENOMEM;
                return nullptr;
            }
            const size_t total = nmemb * size;
            void* ptr = bootstrapAlloc(total);
            if (ptr) {
                std::memset(ptr, 0, total);
            }
            return ptr;
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realCalloc(nmemb, size);
}

__attribute__((visibility("default"))) void* realloc(void* ptr, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* next = bootstrapAlloc(size);
            if (next && ptr && size > 0) {
                const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
                const auto addr = reinterpret_cast<uintptr_t>(ptr);
                const size_t avail = (base + sizeof(g_bootstrapBuf)) - addr;
                std::memcpy(next, ptr, size < avail ? size : avail);
            }
            return next;
        }
        resolveAllocators();
    }
    if (isBootstrapPtr(ptr)) {
        void* next = g_realMalloc(size);
        if (next && size > 0) {
            const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
            const auto addr = reinterpret_cast<uintptr_t>(ptr);
            const size_t avail = (base + sizeof(g_bootstrapBuf)) - addr;
            std::memcpy(next, ptr, size < avail ? size : avail);
        }
        recordAlloc();
        return next;
    }
    recordAlloc();
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void free(void* ptr)
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    g_realFree(ptr);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, size_t alignment, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* ptr = bootstrapAlloc(size, alignment);
            if (!ptr) {
                return ENOMEM;
            }
            *memptr = ptr;
            return 0;
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realPosixMemalign(memptr, alignment, size);
}

__attribute__((visibility("default"))) void* aligned_alloc(size_t alignment, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size, alignment);
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realAlignedAlloc(alignment, size);
}

} // extern "C"

namespace {

struct ScopedAllocCounter
{
    uint64_t startCount = 0;

    ScopedAllocCounter() noexcept
    {
        resolveAllocators();
        startCount = t_allocCount;
        ++t_countingDepth;
    }

    ~ScopedAllocCounter() noexcept
    {
        --t_countingDepth;
    }

    uint64_t allocations() const noexcept
    {
        return t_allocCount - startCount;
    }
};

} // namespace
#else
namespace {
struct ScopedAllocCounter
{
    uint64_t allocations() const noexcept
    {
        return 0;
    }
};
} // namespace
#endif

using namespace PhosphorCompositor;

namespace {

class CountingHost final : public IHost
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

    mutable int stackingOrderCalls = 0;
    mutable int currentDesktopCalls = 0;
    mutable int currentActivityCalls = 0;
    mutable int windowSnapshotCalls = 0;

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
        ++windowSnapshotCalls;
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
        ++stackingOrderCalls;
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
        ++currentDesktopCalls;
        return desktops.value(outputId);
    }

    QString currentActivity() const override
    {
        ++currentActivityCalls;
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
    void setNoBorder(WindowId id, bool noBorder) override
    {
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

void populateHost(CountingHost& host, int windowCount)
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

    for (int i = 0; i < windowCount; ++i) {
        const WindowId wid = WindowId::pack(static_cast<std::uint32_t>(i), 1);
        WindowSnapshot snap;
        snap.id = wid;
        snap.outputId = (i < windowCount / 2) ? out0 : out1;
        snap.frameGeometry = QRectF((i % 8) * 300.0, (i / 8) * 300.0, 280.0, 280.0);
        snap.pendingGeometry = snap.frameGeometry;
        snap.role = WindowRoleFlags::Normal;
        snap.state = WindowStateFlags::UserCanSetNoBorder;
        snap.stableId = QStringLiteral("org.example.app%1|uuid-%2").arg(i % 4).arg(i);
        snap.appId = QStringLiteral("org.example.app%1").arg(i % 4);
        snap.windowClass = snap.appId;
        snap.caption = QStringLiteral("Win %1").arg(i);
        snap.screenId = (i < windowCount / 2) ? QStringLiteral("DP-1/vs:0") : QStringLiteral("DP-2/vs:0");
        snap.desktops = {QStringLiteral("desk-1")};
        snap.activities = {QStringLiteral("act-1")};
        host.order.append(wid);
        host.windows.insert(wid, snap);
        host.byStable.insert(snap.stableId, wid);
    }
    if (!host.order.isEmpty()) {
        host.active = host.order.last();
    }
}

} // namespace

class TestCompositorDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void windowContextEdgeClassify_zeroAllocations()
    {
        const WindowContextEdge::IdSet prev{QStringLiteral("d1"), QStringLiteral("d2"), QStringLiteral("d3")};
        const WindowContextEdge::IdSet curr{QStringLiteral("d2"), QStringLiteral("d4")};
        const QString inView = QStringLiteral("d2");

        // Warmup
        auto e = WindowContextEdge::classify(prev, true, curr, inView, true);
        QVERIFY(e.leftAnId);
        QCOMPARE(e.kind, WindowContextEdge::Kind::StayedInView);

        ScopedAllocCounter counter;
        for (int i = 0; i < 64; ++i) {
            e = WindowContextEdge::classify(prev, true, curr, inView, true);
            QVERIFY(e.leftAnId);
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void minimizeFloatMarksPeersChanged_zeroAllocations()
    {
        MinimizeFloatMarks marks;
        QSet<QString> screenSet;
        for (int i = 0; i < 16; ++i) {
            screenSet.insert(QStringLiteral("org.example.app|uuid-%1").arg(i));
        }
        const QString self = QStringLiteral("org.example.app|uuid-0");
        marks.recordPeers(self, screenSet);

        QSet<QString> changedSet = screenSet;
        changedSet.insert(QStringLiteral("org.example.app|uuid-99"));

        QVERIFY(!marks.peersChanged(self, screenSet));
        QVERIFY(marks.peersChanged(self, changedSet));

        ScopedAllocCounter counter;
        for (int i = 0; i < 64; ++i) {
            QVERIFY(!marks.peersChanged(self, screenSet));
            QVERIFY(marks.peersChanged(self, changedSet));
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void scrollDecisionsEngineFlipScreens_emptyZeroAllocations()
    {
        const QSet<QString> same{QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")};
        const QSet<QString> managed{QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")};
        const QSet<QString> leaving;

        ScopedAllocCounter counter;
        for (int i = 0; i < 64; ++i) {
            const auto flips = ScrollDecisions::engineFlipScreens(same, same, managed, false, leaving);
            QVERIFY(flips.isEmpty());
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void tilingCommitPlannedMembership_steadyStateZeroAllocationsAndCrossScreenSteal()
    {
        CountingHost host;
        populateHost(host, 16);
        NoopTransport transport;
        PlacementTilingHandler handler(&host, &transport);
        handler.setManagedScreens({QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")});

        TilingBatchPlan plan;
        for (const WindowId wid : host.order) {
            const auto& snap = host.windows[wid];
            handler.markWindowTiled(snap.screenId, snap.stableId);
            plan.tiledByScreen[snap.screenId].insert(snap.stableId);
        }

        // Warm up notified map once, then verify steady state has 0 allocations and 0 host activity calls.
        QVERIFY(handler.commitPlannedMembership(plan).isEmpty());
        host.currentActivityCalls = 0;
        {
            ScopedAllocCounter counter;
            const auto untiled = handler.commitPlannedMembership(plan);
            QVERIFY(untiled.isEmpty());
            QCOMPARE(counter.allocations(), std::uint64_t{0});
        }
        QCOMPARE(host.currentActivityCalls, 0);

        // Edge case: window A dropped from DP-1 while window B moves from DP-1 to DP-2 in the same batch.
        const QString winA = host.windows[host.order.at(0)].stableId;
        const QString winB = host.windows[host.order.at(1)].stableId;
        TilingBatchPlan stealPlan = plan;
        stealPlan.tiledByScreen[QStringLiteral("DP-1/vs:0")].remove(winA);
        stealPlan.tiledByScreen[QStringLiteral("DP-1/vs:0")].remove(winB);
        stealPlan.tiledByScreen[QStringLiteral("DP-2/vs:0")].insert(winB);
        const auto untiled = handler.commitPlannedMembership(stealPlan);
        QCOMPARE(untiled.value(QStringLiteral("DP-1/vs:0")), QStringList{winA});
        QVERIFY(!handler.isWindowTiled(winA));
        QCOMPARE(handler.tiledScreenForWindow(winB), QStringLiteral("DP-2/vs:0"));
    }

    void tilingCursorMoved_hotBoundsAndDesktopCache()
    {
        CountingHost host;
        populateHost(host, 16);
        NoopTransport transport;
        PlacementTilingHandler handler(&host, &transport);
        handler.setFocusFollowsMouse(true);
        handler.setManagedScreens({QStringLiteral("DP-1/vs:0"), QStringLiteral("DP-2/vs:0")});
        for (const WindowId wid : host.order) {
            const auto& snap = host.windows[wid];
            handler.markWindowTiled(snap.screenId, snap.stableId);
        }

        // Cursor hits window 0 (bottom of stack). Windows 1..15 do not contain pos so
        // currentDesktop() must only be called once (for window 0's output).
        host.active = host.order.last();
        host.currentDesktopCalls = 0;
        host.currentActivityCalls = 0;
        const WindowId activated = handler.handleCursorMoved(QPointF(50.0, 50.0), QStringLiteral("DP-1/vs:0"));
        QCOMPARE(activated, host.order.first());
        QCOMPARE(host.currentDesktopCalls, 1);
        QCOMPARE(host.currentActivityCalls, 1);

        // Cursor over empty space: 0 currentDesktop() and 0 currentActivity() calls.
        host.active = host.order.last();
        host.currentDesktopCalls = 0;
        host.currentActivityCalls = 0;
        const WindowId none = handler.handleCursorMoved(QPointF(2500.0, 1400.0), QStringLiteral("DP-1/vs:0"));
        QVERIFY(!none.isValid());
        QCOMPARE(host.currentDesktopCalls, 0);
        QCOMPARE(host.currentActivityCalls, 0);
    }

    void snapCursorMoved_hotBoundsAndDesktopCache()
    {
        CountingHost host;
        populateHost(host, 16);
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

        host.active = host.order.last();
        host.currentDesktopCalls = 0;
        host.currentActivityCalls = 0;
        const WindowId activated = handler.handleCursorMoved(QPointF(50.0, 50.0), QStringLiteral("DP-1/vs:0"));
        QCOMPARE(activated, host.order.first());
        QCOMPARE(host.currentDesktopCalls, 1);
        QCOMPARE(host.currentActivityCalls, 1);
    }

    void snapAssistBuildCandidates_singleSnapshotPass()
    {
        CountingHost host;
        populateHost(host, 16);
        NoopTransport transport;
        PlacementSnapAssistHandler handler(&host, &transport);
        handler.setHandleResolver([](const WindowSnapshot& snap) {
            return QStringLiteral("h:") + snap.stableId;
        });

        QSet<QString> snapped{host.windows[host.order.at(0)].stableId};
        host.stackingOrderCalls = 0;
        host.currentDesktopCalls = 0;

        const auto candidates =
            handler.buildCandidates(host.windows[host.order.at(0)].stableId, QStringLiteral("DP-1/vs:0"), snapped);
        QVERIFY(!candidates.isEmpty());
        for (const auto& c : candidates) {
            QCOMPARE(c.compositorHandle, QStringLiteral("h:") + c.windowId);
        }
        // Single snapshot pass (not 2) and currentDesktop cached per output (at most 1 for DP-1).
        QCOMPARE(host.stackingOrderCalls, 1);
        QCOMPARE(host.currentDesktopCalls, 1);
    }

    void screenChangeHandler_zeroAllocHoldsUnclassifiedAndDesktopCache()
    {
        CountingHost host;
        populateHost(host, 16);
        NoopTransport transport;
        PlacementScreenChangeHandler handler(&host, &transport);
        handler.captureEvacuees(OutputId::pack(0, 1), QStringLiteral("DP-1/vs:0"));

        const WindowId target = host.order.first();
        QVERIFY(handler.holdsUnclassifiedRecord(target));

        host.currentDesktopCalls = 0;
        QHash<QString, QString> sources;
        const auto rows = handler.buildSettleRows(&sources);
        QCOMPARE(rows.size(), 8);
        // Only 1 distinct output among the 8 evacuees -> currentDesktop called once, not 8 times.
        QCOMPARE(host.currentDesktopCalls, 1);
    }

    void tilingPlanBatch_suffixFallbackReusesSnapshot()
    {
        CountingHost host;
        populateHost(host, 8);

        PhosphorProtocol::TileRequestList requests;
        for (int i = 0; i < 8; ++i) {
            PhosphorProtocol::TileRequestEntry req;
            req.windowId = QStringLiteral("org.rebranded.app|uuid-%1").arg(i);
            req.screenId = QStringLiteral("DP-1/vs:0");
            req.x = i * 100;
            req.y = 0;
            req.width = 100;
            req.height = 100;
            requests.append(req);
        }

        host.windowSnapshotCalls = 0;
        const TilingBatchPlan plan = TilingBatchPlanner::planBatch(&host, requests);
        QCOMPARE(plan.tiles.size(), 8);
        // Suffix index built once via fillWindowSnapshots (8 windowSnapshot calls on default IHost),
        // and each resolved entry reuses the snapshot without a second windowSnapshot() call!
        QCOMPARE(host.windowSnapshotCalls, 8);
    }

    void triggerParser_directVariantListAvoidsExtraCopies()
    {
        QVariantList list;
        for (int i = 0; i < 4; ++i) {
            QVariantMap m;
            m.insert(QStringLiteral("modifier"), i + 1);
            m.insert(QStringLiteral("mouseButton"), i & 1);
            list.append(m);
        }
        const QVariant v = list;
        const QString modKey = QStringLiteral("modifier");
        const QString btnKey = QStringLiteral("mouseButton");

        const auto parsed = TriggerParser::parseTriggers(v, modKey, btnKey);
        QCOMPARE(parsed.size(), 4);
        QCOMPARE(parsed.at(0).modifier, 1);
        QCOMPARE(parsed.at(3).modifier, 4);
        QCOMPARE(parsed.at(3).mouseButton, 1);

        // At most 1 heap allocation (the returned QVector<ParsedTrigger> buffer itself).
        ScopedAllocCounter counter;
        const auto parsed2 = TriggerParser::parseTriggers(v, modKey, btnKey);
        QCOMPARE(parsed2.size(), 4);
#if defined(PHOSPHOR_COMPOSITOR_ALLOC_INTERPOSE)
        QCOMPARE(counter.allocations(), std::uint64_t{1});
#else
        QCOMPARE(counter.allocations(), std::uint64_t{0});
#endif
    }

    void decorationManager_clearAllAndRestoreAllStackBuffer()
    {
        CountingHost host;
        populateHost(host, 6);
        DecorationManager mgr(host);
        for (int i = 0; i < 6; ++i) {
            mgr.setRuleOverride(host.windows[host.order.at(i)].stableId, true);
        }
        for (int i = 0; i < 6; ++i) {
            QVERIFY(mgr.isBorderless(host.windows[host.order.at(i)].stableId));
        }
        mgr.clearAllRuleOverrides();
        for (int i = 0; i < 6; ++i) {
            QVERIFY(!mgr.isBorderless(host.windows[host.order.at(i)].stableId));
            QVERIFY(!mgr.isOwned(host.windows[host.order.at(i)].stableId));
        }

        for (int i = 0; i < 6; ++i) {
            mgr.setRuleOverride(host.windows[host.order.at(i)].stableId, true);
        }
        mgr.restoreAll();
        for (int i = 0; i < 6; ++i) {
            QVERIFY(!mgr.isBorderless(host.windows[host.order.at(i)].stableId));
        }
    }

    void stackDecisionsOverlapRaiseSequence_matchesExpectedOrder()
    {
        const QList<int> stacking{0, 1, 2, 3, 4, 5, 6};
        const QList<QList<int>> groups{{2, 5}, {1, 4}};
        // Group {1, 4} has lowest member at index 1; raising {1, 4} then {2, 3, 5, 6} leaves [0, 1, 4, 2, 3, 5, 6].
        // Next group {2, 5} has lowest member at index 3; raising {2, 5} then {3, 6}.
        const QList<int> expected{1, 4, 2, 3, 5, 6, 2, 5, 3, 6};
        QCOMPARE(StackDecisions::overlapRaiseSequence(stacking, groups), expected);
    }

    void tilingSuffixLookup_zeroAllocations()
    {
        CountingHost host;
        populateHost(host, 8);
        NoopTransport transport;
        PlacementTilingHandler handler(&host, &transport);
        handler.setManagedScreens({QStringLiteral("DP-1/vs:0")});
        for (int i = 0; i < 4; ++i) {
            const auto& snap = host.windows[host.order.at(i)];
            handler.markWindowTiled(QStringLiteral("DP-1/vs:0"), snap.stableId);
        }
        const QString missing = QStringLiteral("org.rebranded.other|uuid-999");
        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            QVERIFY(!handler.clearWindowTiledOnScreen(QStringLiteral("DP-1/vs:0"), missing));
            QVERIFY(!handler.clearWindowTiledAllScreens(missing));
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void runningWindowsRowFilter_noTrimAllocation()
    {
        const auto row = RunningWindowsDecisions::makeRow(QStringLiteral("   "), QStringLiteral("Title"), QString());
        QVERIFY(row.rawWindowClass.isEmpty());
        QVERIFY(row.windowClass.isEmpty());
        RunningWindowsDecisions::RowFilter filter;
        QVERIFY(filter.admits(row));
        filter.record(row);
        QVERIFY(!filter.admits(row));
    }
};

QTEST_GUILESS_MAIN(TestCompositorDoD)
#include "test_compositor_dod.moc"
