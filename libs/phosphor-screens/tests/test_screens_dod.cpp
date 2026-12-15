// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "FakePhysicalScreenSource.h"
#include "panelparser.h"

#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorScreens/IConfigStore.h>
#include <PhosphorScreens/InMemoryConfigStore.h>
#include <PhosphorScreens/Manager.h>
#include <PhosphorScreens/PhysicalScreen.h>
#include <PhosphorScreens/ScreenIdentity.h>
#include <PhosphorScreens/ScreenInfo.h>
#include <PhosphorScreens/Swapper.h>
#include <PhosphorScreens/VirtualScreen.h>

#include <QGuiApplication>
#include <QLoggingCategory>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QScreen>
#include <QSignalSpy>
#include <QSize>
#include <QTest>
#include <QVector>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#ifndef Q_MOC_RUN
#if defined(__SANITIZE_ADDRESS__)
#define PS_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PS_HAS_ASAN 1
#else
#define PS_HAS_ASAN 0
#endif
#else
#define PS_HAS_ASAN 0
#endif

#if !PS_HAS_ASAN
#include <dlfcn.h>

namespace {

thread_local bool t_countAllocs = false;
thread_local bool t_inHook = false;
thread_local bool t_resolving = false;
thread_local uint64_t t_newCount = 0;
thread_local uint64_t t_mallocCount = 0;

using MallocFn = void* (*)(size_t);
using CallocFn = void* (*)(size_t, size_t);
using ReallocFn = void* (*)(void*, size_t);
using FreeFn = void (*)(void*);

std::atomic<MallocFn> g_realMalloc{nullptr};
std::atomic<CallocFn> g_realCalloc{nullptr};
std::atomic<ReallocFn> g_realRealloc{nullptr};
std::atomic<FreeFn> g_realFree{nullptr};
// 0 = uninitialized, 1 = resolving on one thread, 2 = ready.
std::atomic<int> g_initState{0};

// Static bootstrap pool used only while dlsym(RTLD_NEXT, ...) initializes on the resolving thread.
alignas(16) unsigned char g_bootstrapPool[16384];
std::atomic<size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    const auto begin = reinterpret_cast<uintptr_t>(g_bootstrapPool);
    const auto end = begin + sizeof(g_bootstrapPool);
    return addr >= begin && addr < end;
}

void* bootstrapAlloc(size_t bytes) noexcept
{
    const size_t minBytes = bytes == 0 ? 16u : bytes;
    const size_t aligned = (minBytes + 15u) & ~size_t(15u);
    const size_t off = g_bootstrapOffset.fetch_add(aligned, std::memory_order_relaxed);
    if (off + aligned > sizeof(g_bootstrapPool)) {
        return nullptr;
    }
    return g_bootstrapPool + off;
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
        return;
    }
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        t_resolving = true;
        g_realMalloc.store(reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc")), std::memory_order_relaxed);
        g_realCalloc.store(reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc")), std::memory_order_relaxed);
        g_realRealloc.store(reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc")), std::memory_order_relaxed);
        g_realFree.store(reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free")), std::memory_order_relaxed);
        t_resolving = false;
        g_initState.store(2, std::memory_order_release);
        return;
    }
    if (t_resolving) {
        return;
    }
    while (g_initState.load(std::memory_order_acquire) != 2) { }
}

__attribute__((constructor(101))) void preResolveAllocators() noexcept
{
    resolveAllocators();
}

struct ScopedAllocCounter
{
    ScopedAllocCounter()
    {
        t_newCount = 0;
        t_mallocCount = 0;
        t_countAllocs = true;
    }
    ~ScopedAllocCounter()
    {
        t_countAllocs = false;
    }
    void stop()
    {
        t_countAllocs = false;
    }
    uint64_t newAllocs() const
    {
        return t_newCount;
    }
    uint64_t mallocAllocs() const
    {
        return t_mallocCount;
    }
    uint64_t totalAllocs() const
    {
        return t_newCount + t_mallocCount;
    }
};

} // namespace

#define PS_INTERPOSE_EXPORT __attribute__((visibility("default")))

extern "C" PS_INTERPOSE_EXPORT void* malloc(size_t size)
{
    if (t_resolving) {
        return bootstrapAlloc(size);
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const MallocFn realMalloc = g_realMalloc.load(std::memory_order_relaxed);
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_mallocCount;
        void* p = realMalloc(size);
        t_inHook = false;
        return p;
    }
    return realMalloc(size);
}

extern "C" PS_INTERPOSE_EXPORT void* calloc(size_t count, size_t size)
{
    if (t_resolving) {
        const size_t total = count * size;
        void* p = bootstrapAlloc(total);
        if (p) {
            std::memset(p, 0, total);
        }
        return p;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const CallocFn realCalloc = g_realCalloc.load(std::memory_order_relaxed);
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_mallocCount;
        void* p = realCalloc(count, size);
        t_inHook = false;
        return p;
    }
    return realCalloc(count, size);
}

extern "C" PS_INTERPOSE_EXPORT void* realloc(void* ptr, size_t size)
{
    if (t_resolving) {
        void* fresh = bootstrapAlloc(size);
        if (fresh && ptr && isBootstrapPtr(ptr)) {
            const auto* src = static_cast<const unsigned char*>(ptr);
            const auto* dst = static_cast<const unsigned char*>(fresh);
            const size_t avail = static_cast<size_t>(dst - src);
            std::memmove(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const MallocFn realMalloc = g_realMalloc.load(std::memory_order_relaxed);
    const ReallocFn realRealloc = g_realRealloc.load(std::memory_order_relaxed);
    if (isBootstrapPtr(ptr)) {
        void* fresh = realMalloc(size);
        if (fresh && size > 0) {
            const auto* src = static_cast<const unsigned char*>(ptr);
            const auto* end = g_bootstrapPool + sizeof(g_bootstrapPool);
            const size_t avail = static_cast<size_t>(end - src);
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_mallocCount;
        void* p = realRealloc(ptr, size);
        t_inHook = false;
        return p;
    }
    return realRealloc(ptr, size);
}

extern "C" PS_INTERPOSE_EXPORT void free(void* ptr)
{
    if (!ptr || isBootstrapPtr(ptr) || t_resolving) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const FreeFn realFree = g_realFree.load(std::memory_order_relaxed);
    realFree(ptr);
}

PS_INTERPOSE_EXPORT void* operator new(size_t size)
{
    if (t_resolving) {
        void* p = bootstrapAlloc(size == 0 ? 1 : size);
        if (!p) {
            std::abort();
        }
        return p;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const MallocFn realMalloc = g_realMalloc.load(std::memory_order_relaxed);
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_newCount;
        void* p = realMalloc(size == 0 ? 1 : size);
        t_inHook = false;
        if (!p) {
            std::abort();
        }
        return p;
    }
    void* p = realMalloc(size == 0 ? 1 : size);
    if (!p) {
        std::abort();
    }
    return p;
}

PS_INTERPOSE_EXPORT void* operator new[](size_t size)
{
    return ::operator new(size);
}

PS_INTERPOSE_EXPORT void* operator new(size_t size, std::align_val_t align)
{
    if (g_initState.load(std::memory_order_acquire) != 2 && !t_resolving) {
        resolveAllocators();
    }
    const size_t a = static_cast<size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<size_t>(align);
    void* p = nullptr;
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_newCount;
        const int rc = posix_memalign(&p, a, size == 0 ? 1 : size);
        t_inHook = false;
        if (rc != 0 || !p) {
            std::abort();
        }
        return p;
    }
    if (posix_memalign(&p, a, size == 0 ? 1 : size) != 0 || !p) {
        std::abort();
    }
    return p;
}

PS_INTERPOSE_EXPORT void* operator new[](size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

PS_INTERPOSE_EXPORT void operator delete(void* ptr) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete[](void* ptr) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete(void* ptr, size_t) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete[](void* ptr, size_t) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete(void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete(void* ptr, size_t, std::align_val_t) noexcept
{
    free(ptr);
}

PS_INTERPOSE_EXPORT void operator delete[](void* ptr, size_t, std::align_val_t) noexcept
{
    free(ptr);
}
#endif // !PS_HAS_ASAN
#endif // Q_MOC_RUN

using PhosphorScreens::FakePhysicalScreenSource;
using PhosphorScreens::IConfigStore;
using PhosphorScreens::InMemoryConfigStore;
using PhosphorScreens::PhysicalScreen;
using PhosphorScreens::ScreenManager;
using PhosphorScreens::ScreenManagerConfig;
using PhosphorScreens::VirtualScreenConfig;
using PhosphorScreens::VirtualScreenDef;
using PhosphorScreens::VirtualScreenSwapper;
namespace Detail = PhosphorScreens::Detail;

namespace {

VirtualScreenConfig makeGridConfig(const QString& physId, int cols, int rows)
{
    VirtualScreenConfig cfg;
    cfg.physicalScreenId = physId;
    cfg.screens.reserve(cols * rows);
    const qreal w = 1.0 / static_cast<qreal>(cols);
    const qreal h = 1.0 / static_cast<qreal>(rows);
    int idx = 0;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            VirtualScreenDef def;
            def.index = idx;
            def.id = PhosphorIdentity::VirtualScreenId::make(physId, idx);
            def.physicalScreenId = physId;
            def.displayName = QStringLiteral("VS-%1").arg(idx);
            def.region = QRectF(c * w, r * h, w, h);
            cfg.screens.append(def);
            ++idx;
        }
    }
    return cfg;
}

class RawUnvalidatedStore : public IConfigStore
{
public:
    QHash<QString, VirtualScreenConfig> data;

    QHash<QString, VirtualScreenConfig> loadAll() const override
    {
        return data;
    }
    VirtualScreenConfig get(const QString& physicalScreenId) const override
    {
        return data.value(physicalScreenId);
    }
    bool save(const QString& physicalScreenId, const VirtualScreenConfig& config) override
    {
        data.insert(physicalScreenId, config);
        return true;
    }
    bool remove(const QString& physicalScreenId) override
    {
        return data.remove(physicalScreenId) > 0;
    }
};

} // namespace

class TestScreensDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    void initTestCase()
    {
        QLoggingCategory::setFilterRules(QStringLiteral("phosphor.screens.debug=false\nphosphor.screens.info=false"));
        qRegisterMetaType<PhysicalScreen>();
    }

    void hotQueriesAreZeroAllocation()
    {
#if PS_HAS_ASAN
        QSKIP("Allocator interposition is disabled under ASan");
#else
        FakePhysicalScreenSource source;
        const QString id0 = QStringLiteral("Dell:U2722D:1001");
        const QString id1 = QStringLiteral("LG:UltraWide:2001");
        source.addScreen(QStringLiteral("DP-1"), QRect(0, 0, 2560, 1440), id0);
        source.addScreen(QStringLiteral("DP-2"), QRect(2560, 0, 3440, 1440), id1);

        ScreenManager mgr(ScreenManagerConfig{.physicalScreenSource = &source, .useGeometrySensors = false});
        mgr.start();
        mgr.setCompositorAvailableGeometry(QStringLiteral("DP-1"), QRect(0, 36, 2560, 1404));
        mgr.setCompositorAvailableGeometry(QStringLiteral("DP-2"), QRect(2560, 0, 3440, 1400));
        mgr.setCompositorPixelSize(QStringLiteral("DP-1"), QSize(3840, 2160));
        mgr.acceptCompositorPixelSize(QStringLiteral("DP-1"));
        mgr.seedPixelSize(id1, QSize(3440, 1440));

        const VirtualScreenConfig cfg0 = makeGridConfig(id0, 2, 2);
        QVERIFY(mgr.setVirtualScreenConfig(id0, cfg0));
        const QString vs0 = cfg0.screens[0].id;
        const QString vs3 = cfg0.screens[3].id;
        const PhysicalScreen phys0 = mgr.physicalScreenFor(id0);

        // Prime lazy topology and pixel-size caches before measuring steady state.
        QCOMPARE(mgr.screenGeometry(vs0), QRect(0, 0, 1280, 720));
        QCOMPARE(mgr.pixelSize(vs0), std::optional<QSize>(QSize(1920, 1080)));

        // Positive control 1: cross-DSO operator new inside libPhosphorScreensRuntime.
        {
            ScopedAllocCounter probeNew;
            ScreenManager defaultMgr(ScreenManagerConfig{.useGeometrySensors = false});
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorScreensRuntime");
            QVERIFY(!defaultMgr.isPanelGeometryReady());
        }

        // Positive control 2: cross-DSO Qt malloc inside libPhosphorScreensRuntime.
        {
            ScopedAllocCounter probeMalloc;
            const QStringList ids = mgr.virtualScreenIdsFor(id0);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO Qt malloc inside libPhosphorScreensRuntime");
            QCOMPARE(ids.size(), 4);
        }

        const QString panelOutput =
            QStringLiteral("PANEL:0:top:36:0,0,2560,1440\nPANEL:1:bottom:40:2560,0,3440,1440\n");
        VirtualScreenConfig rotateCfg = makeGridConfig(id0, 2, 2);
        const QVector<QString> ring{rotateCfg.screens[0].id, rotateCfg.screens[1].id, rotateCfg.screens[3].id,
                                    rotateCfg.screens[2].id};

        QRect g0;
        QRect avail0;
        QRect physAvail0;
        VirtualScreenDef::PhysicalEdges edges0;
        PhysicalScreen foundPhys;
        std::optional<QSize> pxVs;
        bool pxReported = false;
        QString hitVs;
        QString hitPhys;
        QString hitFallback;
        bool validOk = false;
        bool rotateOk = false;
        bool allPanelLinesOk = true;
        int panelMatches = 0;

        {
            ScopedAllocCounter counter;
            hitVs = mgr.effectiveScreenAt(QPoint(1900, 1000));
            hitPhys = mgr.effectiveScreenAt(QPoint(3000, 500));
            hitFallback = mgr.virtualScreenAt(QPoint(-50, 100), id0);
            g0 = mgr.screenGeometry(vs0);
            avail0 = mgr.screenAvailableGeometry(vs0);
            physAvail0 = mgr.actualAvailableGeometry(phys0);
            edges0 = mgr.physicalEdgesFor(vs0);
            foundPhys = mgr.physicalScreenFor(vs3);
            pxVs = mgr.pixelSize(vs0);
            pxReported = mgr.isPixelSizeReported(vs0);
            validOk = VirtualScreenConfig::isValid(cfg0, id0, 8);
            rotateOk = rotateCfg.rotateRegions(ring, true);
            panelMatches = Detail::forEachPanelLine(panelOutput, [&allPanelLinesOk](const Detail::ParsedPanelLine& p) {
                if (p.status != Detail::PanelLineStatus::Ok) {
                    allPanelLinesOk = false;
                }
            });
            counter.stop();

            QCOMPARE(counter.totalAllocs(), uint64_t{0});
        }

        QCOMPARE(hitVs, vs3);
        QCOMPARE(hitPhys, id1);
        QCOMPARE(hitFallback, vs0);
        QCOMPARE(g0, QRect(0, 0, 1280, 720));
        QCOMPARE(avail0, QRect(0, 36, 1280, 684));
        QCOMPARE(physAvail0, QRect(0, 36, 2560, 1404));
        QVERIFY(edges0.left && edges0.top && !edges0.right && !edges0.bottom);
        QCOMPARE(foundPhys.name, QStringLiteral("DP-1"));
        QCOMPARE(pxVs, std::optional<QSize>(QSize(1920, 1080)));
        QVERIFY(pxReported);
        QVERIFY(validOk);
        QVERIFY(rotateOk);
        QVERIFY(allPanelLinesOk);
        QCOMPARE(panelMatches, 2);
#endif
    }

    void topologyCoherenceAcrossMutationsAndDrift()
    {
        FakePhysicalScreenSource source;
        const QString bareId = QStringLiteral("Dell:U2722D:AAA");
        const QString disambigId = QStringLiteral("Dell:U2722D:AAA/DP-1");
        source.addScreen(QStringLiteral("DP-1"), QRect(0, 0, 2000, 1000), bareId);

        ScreenManager mgr(ScreenManagerConfig{.physicalScreenSource = &source, .useGeometrySensors = false});
        mgr.start();
        mgr.seedPixelSize(bareId, QSize(4000, 2000));
        mgr.setCompositorAvailableGeometry(QStringLiteral("DP-1"), QRect(0, 40, 2000, 960));

        QVERIFY(mgr.setVirtualScreenConfig(bareId, makeGridConfig(bareId, 2, 1)));
        const QString bareVs0 = PhosphorIdentity::VirtualScreenId::make(bareId, 0);
        const QString bareVs1 = PhosphorIdentity::VirtualScreenId::make(bareId, 1);

        QCOMPARE(mgr.effectiveScreenAt(QPoint(100, 500)), bareVs0);
        QCOMPARE(mgr.effectiveScreenAt(QPoint(1500, 500)), bareVs1);
        QCOMPARE(mgr.screenAvailableGeometry(bareVs0), QRect(0, 40, 1000, 960));
        QCOMPARE(mgr.pixelSize(bareVs0), std::optional<QSize>(QSize(2000, 2000)));
        QVERIFY(!mgr.isPixelSizeReported(bareVs0));

        // Move and resize output -> topology & available rects update.
        source.moveScreen(QStringLiteral("DP-1"), QRect(100, 50, 3000, 1500));
        QCOMPARE(mgr.screenGeometry(bareVs0), QRect(100, 50, 1500, 1500));
        QCOMPARE(mgr.effectiveScreenAt(QPoint(1700, 200)), bareVs1);

        // Compositor pixel size accepted -> overrides seed and marks reported.
        mgr.setCompositorPixelSize(QStringLiteral("DP-1"), QSize(6000, 3000));
        mgr.acceptCompositorPixelSize(QStringLiteral("DP-1"));
        QCOMPARE(mgr.pixelSize(bareVs1), std::optional<QSize>(QSize(3000, 3000)));
        QVERIFY(mgr.isPixelSizeReported(bareVs1));

        // Identifier drift: sibling monitor joins, DP-1 promotes to disambiguated ID.
        QSignalSpy driftSpy(&mgr, &ScreenManager::screenIdentifierChanged);
        source.setIdentifier(QStringLiteral("DP-1"), disambigId);
        source.addScreen(QStringLiteral("DP-2"), QRect(3100, 50, 2000, 1000), QStringLiteral("Dell:U2722D:AAA/DP-2"));
        QCOMPARE(driftSpy.count(), 1);
        const QString newVs0 = PhosphorIdentity::VirtualScreenId::make(disambigId, 0);
        QCOMPARE(mgr.effectiveScreenAt(QPoint(200, 200)), newVs0);
        QCOMPARE(mgr.pixelSize(newVs0), std::optional<QSize>(QSize(3000, 3000)));
        QVERIFY(mgr.isPixelSizeReported(newVs0));

        // stop() clears the topology table. Calling start() rebuilds it cleanly.
        mgr.stop();
        QVERIFY(mgr.effectiveScreenAt(QPoint(200, 200)).isEmpty());
        mgr.start();
        QCOMPARE(mgr.effectiveScreenAt(QPoint(200, 200)), newVs0);
        // After stop/start, accepted compositor size was dropped, so migrated seed answers.
        QCOMPARE(mgr.pixelSize(newVs0), std::optional<QSize>(QSize(2000, 2000)));
        QVERIFY(!mgr.isPixelSizeReported(newVs0));
    }

    void connectorKeyedAndUntrackedVirtualFallbacksWork()
    {
        FakePhysicalScreenSource source;
        const QString physId = QStringLiteral("Dell:U2722D:999");
        source.addScreen(QStringLiteral("DP-1"), QRect(0, 0, 2000, 1000), physId);

        ScreenManager mgr(ScreenManagerConfig{.physicalScreenSource = &source, .useGeometrySensors = false});
        mgr.start();
        mgr.setCompositorPixelSize(QStringLiteral("DP-1"), QSize(4000, 2000));
        mgr.acceptCompositorPixelSize(QStringLiteral("DP-1"));

        // Key a config under connector name ("DP-1") rather than identifier.
        QVERIFY(mgr.setVirtualScreenConfig(QStringLiteral("DP-1"), makeGridConfig(QStringLiteral("DP-1"), 2, 1)));
        const QString connVs0 = QStringLiteral("DP-1/vs:0");
        QCOMPARE(mgr.screenGeometry(connVs0), QRect(0, 0, 1000, 1000));
        QCOMPARE(mgr.screenAvailableGeometry(connVs0), QRect(0, 0, 1000, 1000));
        QCOMPARE(mgr.virtualScreenAt(QPoint(200, 200), QStringLiteral("DP-1")), connVs0);
        QCOMPARE(mgr.pixelSize(connVs0), std::optional<QSize>(QSize(2000, 2000)));
        QVERIFY(mgr.isPixelSizeReported(connVs0));

        // Untracked physical screen with a config still answers physicalEdgesFor.
        const QString ghostPhys = QStringLiteral("Ghost:Mon:1");
        QVERIFY(mgr.setVirtualScreenConfig(ghostPhys, makeGridConfig(ghostPhys, 2, 1)));
        const auto ghostEdges = mgr.physicalEdgesFor(PhosphorIdentity::VirtualScreenId::make(ghostPhys, 0));
        QVERIFY(ghostEdges.left && ghostEdges.top && !ghostEdges.right && ghostEdges.bottom);
    }

    void largeVirtualScreenConfigsExerciseHeapFallbacks()
    {
        // > 16 virtual screens exercises heap fallback in isValid, rotateRegions,
        // setVirtualScreenConfig regionsOnly check, and VirtualScreenSwapper.
        const QString physId = QStringLiteral("Mega:Monitor:1");
        VirtualScreenConfig cfg;
        cfg.physicalScreenId = physId;
        constexpr int kCount = 20;
        const qreal sliceW = 1.0 / static_cast<qreal>(kCount);
        for (int i = 0; i < kCount; ++i) {
            VirtualScreenDef def;
            def.index = 100 + i; // >= 64 exercises stack + QSet overflow in isValid()
            def.id = PhosphorIdentity::VirtualScreenId::make(physId, def.index);
            def.physicalScreenId = physId;
            def.displayName = QStringLiteral("Strip-%1").arg(i);
            def.region = QRectF(i * sliceW, 0.0, sliceW, 1.0);
            cfg.screens.append(def);
        }

        QString err;
        QVERIFY2(VirtualScreenConfig::isValid(cfg, physId, /*max=*/0, &err), qPrintable(err));

        // Duplicate large index (> 64 + beyond 16-entry stack buffer) must be rejected.
        VirtualScreenConfig dupCfg = cfg;
        dupCfg.screens.last().index = dupCfg.screens[17].index;
        dupCfg.screens.last().id = dupCfg.screens[17].id;
        QVERIFY(!VirtualScreenConfig::isValid(dupCfg, physId, 0, &err));
        QVERIFY(err.contains(QLatin1String("duplicate")));

        // rotateRegions with > 16 entries CW + CCW is identity.
        QVector<QString> ring;
        ring.reserve(kCount);
        for (const auto& def : std::as_const(cfg.screens)) {
            ring.append(def.id);
        }
        VirtualScreenConfig rotated = cfg;
        QVERIFY(rotated.rotateRegions(ring, true));
        QCOMPARE(rotated.screens[0].region, cfg.screens[1].region);
        QVERIFY(rotated.rotateRegions(ring, false));
        QCOMPARE(rotated.screens, cfg.screens);

        // ScreenManager regionsOnly detection with > 16 entries emits virtualScreenRegionsChanged.
        FakePhysicalScreenSource source;
        source.addScreen(QStringLiteral("DP-1"), QRect(0, 0, 4000, 1000), physId);
        ScreenManager mgr(ScreenManagerConfig{.physicalScreenSource = &source,
                                              .useGeometrySensors = false,
                                              .maxVirtualScreensPerPhysical = 0});
        mgr.start();
        QVERIFY(mgr.setVirtualScreenConfig(physId, cfg));
        QSignalSpy regionsSpy(&mgr, &ScreenManager::virtualScreenRegionsChanged);
        QSignalSpy topoSpy(&mgr, &ScreenManager::virtualScreensChanged);
        rotated = cfg;
        QVERIFY(rotated.rotateRegions(ring, true));
        QVERIFY(mgr.setVirtualScreenConfig(physId, rotated));
        QCOMPARE(regionsSpy.count(), 1);
        QCOMPARE(topoSpy.count(), 0);

        // Swapper swapInDirection & rotate with > 16 entries (horizontal collinear strip).
        InMemoryConfigStore store(/*maxScreensPerPhysical=*/0);
        QVERIFY(store.save(physId, cfg));
        VirtualScreenSwapper swapper(&store);
        QCOMPARE(swapper.swapInDirection(cfg.screens[0].id, QStringLiteral("right")), VirtualScreenSwapper::Result::Ok);
        QCOMPARE(store.get(physId).screens[0].region, cfg.screens[1].region);
        QCOMPARE(swapper.rotate(physId, true), VirtualScreenSwapper::Result::Ok);
        QCOMPARE(swapper.rotate(physId, false), VirtualScreenSwapper::Result::Ok);
    }

    void swapperRejectsDuplicateIdsInUnvalidatedStore()
    {
        const QString physId = QStringLiteral("Dup:Mon:1");
        RawUnvalidatedStore store;
        VirtualScreenConfig bad = makeGridConfig(physId, 2, 1);
        bad.screens[1].id = bad.screens[0].id;
        store.data.insert(physId, bad);

        VirtualScreenSwapper swapper(&store);
        QCOMPARE(swapper.rotate(physId, true), VirtualScreenSwapper::Result::SwapFailed);
        // Loop selects the last matching index (screens[1], the right half).
        // Swapping left hits the duplicate id at index 0.
        QCOMPARE(swapper.swapInDirection(bad.screens[0].id, QStringLiteral("left")),
                 VirtualScreenSwapper::Result::SwapFailed);
    }

    void unnamedInvalidTrackedScreenFallsBackCleanly()
    {
        class UnnamedScreenSource : public PhosphorScreens::IPhysicalScreenSource
        {
        public:
            QVector<PhysicalScreen> list;
            QVector<PhysicalScreen> screens() const override
            {
                return list;
            }
            PhysicalScreen primaryScreen() const override
            {
                return list.isEmpty() ? PhysicalScreen{} : list.first();
            }
        };

        UnnamedScreenSource source;
        QScreen* realScreen = QGuiApplication::primaryScreen();
        PhysicalScreen unnamed;
        unnamed.name = QString(); // invalid (isValid() == false), matching default offscreen QScreen
        unnamed.identifier = QString();
        unnamed.geometry = QRect(0, 0, 800, 600);
        unnamed.qscreen = realScreen;
        source.list.append(unnamed);

        ScreenManager mgr(ScreenManagerConfig{.physicalScreenSource = &source, .useGeometrySensors = false});
        mgr.start();

        // Empty query must not resolve to an unnamed (invalid) tracked screen.
        QVERIFY(!mgr.physicalScreenFor(QString()).isValid());
        QVERIFY(!mgr.screenGeometry(QString()).isValid());
        QVERIFY(!mgr.screenAvailableGeometry(QString()).isValid());
        // QScreen* bridge falls back to QScreen::availableGeometry() instead of
        // routing through the invalid tracked entry and returning an empty rect.
        if (realScreen) {
            QCOMPARE(mgr.actualAvailableGeometry(realScreen), realScreen->availableGeometry());
            QCOMPARE(mgr.logicalScale(realScreen), realScreen->devicePixelRatio());
        }
    }

    void panelParserHandlesAllWireFormatsAndEdgeCases()
    {
        // Multi-line output with negative origins, no-geometry line, and noise.
        const QString sample = QStringLiteral(
            "noise before\n"
            "PANEL:0:top:44:-1920,-1080,1920,1080\n"
            "prefix PANEL:1:bottom:36:0,0,2560,1440\n"
            "PANEL:2:left:50\n"
            "PANEL:3:right:48:\n"
            "PANEL:4:top:41.666:0,0,1920,1080\n"
            "PANEL:999999999999:top:40:0,0,1920,1080\n"
            "PANEL:0:top:999999999999:0,0,1920,1080\n"
            "PANEL:0:top:40:0,0,999999999999,1080\n");

        QVector<Detail::ParsedPanelLine> parsed;
        const int count = Detail::forEachPanelLine(sample, [&parsed](const Detail::ParsedPanelLine& p) {
            parsed.append(p);
        });

        // Trailing colon ("PANEL:3:right:48:") and fractional offset ("41.666") do not match.
        QCOMPARE(count, 6);
        QCOMPARE(parsed.size(), 6);
        QCOMPARE(parsed[0].status, Detail::PanelLineStatus::Ok);
        QCOMPARE(parsed[0].screenIndex, 0);
        QCOMPARE(parsed[0].location, QStringView(u"top"));
        QCOMPARE(parsed[0].offset, 44);
        QVERIFY(parsed[0].hasGeometry);
        QCOMPARE(parsed[0].geometry, QRect(-1920, -1080, 1920, 1080));

        QCOMPARE(parsed[1].status, Detail::PanelLineStatus::Ok);
        QCOMPARE(parsed[1].screenIndex, 1);
        QCOMPARE(parsed[1].location, QStringView(u"bottom"));
        QCOMPARE(parsed[1].offset, 36);
        QCOMPARE(parsed[1].geometry, QRect(0, 0, 2560, 1440));

        QCOMPARE(parsed[2].status, Detail::PanelLineStatus::Ok);
        QCOMPARE(parsed[2].screenIndex, 2);
        QVERIFY(!parsed[2].hasGeometry);

        QCOMPARE(parsed[3].status, Detail::PanelLineStatus::InvalidIndex);
        QCOMPARE(parsed[4].status, Detail::PanelLineStatus::InvalidOffset);
        QCOMPARE(parsed[5].status, Detail::PanelLineStatus::InvalidGeometry);

        // Format-drift signal: fractional-only reply produces 0 matches.
        const QString drifted = QStringLiteral("PANEL:0:top:41.5:0,0,1920,1080\n");
        QCOMPARE(Detail::forEachPanelLine(drifted, [](const Detail::ParsedPanelLine&) { }), 0);
    }

    void screenIdentityFlatCachesResolveAndInvalidate()
    {
        const auto screens = QGuiApplication::screens();
        if (screens.size() < 2 || screens[0]->name().isEmpty()) {
            QSKIP("Named two-screen offscreen fixture required");
        }
        PhosphorScreens::ScreenIdentity::reset();

        const QString id0 = PhosphorScreens::ScreenIdentity::identifierFor(screens[0]);
        const QString id1 = PhosphorScreens::ScreenIdentity::identifierFor(screens[1]);
        QVERIFY(!id0.isEmpty());
        QVERIFY(!id1.isEmpty());
        QVERIFY(id0 != id1);

        const QString vs0 = PhosphorIdentity::VirtualScreenId::make(id0, 0);
        QCOMPARE(PhosphorScreens::ScreenIdentity::findByIdOrName(vs0), screens[0]);
        // Second call hits flat reverse cache.
        QCOMPARE(PhosphorScreens::ScreenIdentity::findByIdOrName(vs0), screens[0]);
        QCOMPARE(PhosphorScreens::ScreenIdentity::findByIdOrName(screens[1]->name()), screens[1]);

        // Invalidate one connector and verify recomputation still succeeds.
        PhosphorScreens::ScreenIdentity::invalidateEdidCache(screens[0]->name());
        QCOMPARE(PhosphorScreens::ScreenIdentity::identifierFor(screens[0]), id0);
        QCOMPARE(PhosphorScreens::ScreenIdentity::findByIdOrName(vs0), screens[0]);

        PhosphorScreens::ScreenIdentity::invalidateComputedIdentifiers();
        QCOMPARE(PhosphorScreens::ScreenIdentity::findByIdOrName(id1), screens[1]);
    }
};

QTEST_MAIN(TestScreensDod)
#include "test_screens_dod.moc"
