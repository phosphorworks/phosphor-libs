// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayer/PhosphorLayer.h>
#include <PhosphorLayer/defaults/JsonSurfaceStore.h>
#include <PhosphorLayer/defaults/XdgToplevelTransport.h>

#include "mocks/mockscreenprovider.h"
#include "mocks/mocktransport.h"
#include "mocks/testroles.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QPointer>
#include <QQuickItem>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

using namespace PhosphorLayer;
using PhosphorLayer::Testing::MockScreenProvider;
using PhosphorLayer::Testing::MockTransport;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_LAYER_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_LAYER_HAS_SANITIZER 1
#else
#define PHOSPHOR_LAYER_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_LAYER_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHOR_LAYER_HAS_SANITIZER
#include <dlfcn.h>

namespace {

thread_local bool t_countAllocs = false;
thread_local std::uint64_t t_newCount = 0;
thread_local std::uint64_t t_mallocCount = 0;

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
    std::uint64_t newAllocs() const
    {
        return t_newCount;
    }
    std::uint64_t mallocAllocs() const
    {
        return t_mallocCount;
    }
    std::uint64_t totalAllocs() const
    {
        return t_newCount + t_mallocCount;
    }
};

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
std::atomic<int> g_initState{0}; // 0=uninit, 1=resolving, 2=ready
thread_local bool t_resolving = false;

alignas(std::max_align_t) unsigned char g_bootstrapBuf[65536];
std::atomic<std::size_t> g_bootstrapOff{0};

void* bootstrapAllocAligned(std::size_t bytes, std::size_t alignment) noexcept
{
    if (bytes == 0) {
        bytes = 1;
    }
    if (alignment < alignof(std::max_align_t)) {
        alignment = alignof(std::max_align_t);
    }
    if (bytes > sizeof(g_bootstrapBuf)) {
        return nullptr;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    std::size_t off = g_bootstrapOff.load(std::memory_order_relaxed);
    for (;;) {
        const std::size_t rem = static_cast<std::size_t>((base + off) % alignment);
        const std::size_t pad = rem == 0 ? 0 : (alignment - rem);
        if (pad > sizeof(g_bootstrapBuf) - off) {
            return nullptr;
        }
        const std::size_t alignedOff = off + pad;
        if (alignedOff > sizeof(g_bootstrapBuf) - bytes) {
            return nullptr;
        }
        if (g_bootstrapOff.compare_exchange_weak(off, alignedOff + bytes, std::memory_order_relaxed)) {
            return g_bootstrapBuf + alignedOff;
        }
    }
}

void* bootstrapAlloc(std::size_t bytes) noexcept
{
    return bootstrapAllocAligned(bytes, alignof(std::max_align_t));
}

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto p = reinterpret_cast<std::uintptr_t>(ptr);
    const auto lo = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    return p >= lo && p < lo + sizeof(g_bootstrapBuf);
}

void ensureRealAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
        return;
    }
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        t_resolving = true;
        g_realMalloc = reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc"));
        g_realCalloc = reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc"));
        g_realRealloc = reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        t_resolving = false;
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
}

__attribute__((constructor(101))) void preResolveAllocators() noexcept
{
    ensureRealAllocators();
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realMalloc(size);
}

__attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > sizeof(g_bootstrapBuf) / nmemb) {
                return nullptr;
            }
            const std::size_t total = nmemb * size;
            void* p = bootstrapAlloc(total);
            if (p) {
                std::memset(p, 0, total);
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realCalloc(nmemb, size);
}

__attribute__((visibility("default"))) void* realloc(void* ptr, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (size == 0) {
                return nullptr;
            }
            void* fresh = bootstrapAlloc(size);
            if (fresh && ptr && isBootstrapPtr(ptr)) {
                const auto avail = static_cast<std::size_t>(static_cast<const unsigned char*>(fresh)
                                                            - static_cast<const unsigned char*>(ptr));
                std::memmove(fresh, ptr, size < avail ? size : avail);
            }
            return fresh;
        }
        ensureRealAllocators();
    }
    if (isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (t_countAllocs) {
            ++t_mallocCount;
        }
        void* fresh = g_realMalloc(size);
        if (fresh) {
            const auto avail = static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf))
                                                        - static_cast<const unsigned char*>(ptr));
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_countAllocs && size > 0) {
        ++t_mallocCount;
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        ensureRealAllocators();
    }
    g_realFree(ptr);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAlloc(size);
            if (!p) {
                std::abort();
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = g_realMalloc(size == 0 ? 1 : size);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    return g_realMalloc(size == 0 ? 1 : size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    const std::size_t alignment = static_cast<std::size_t>(align);
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, alignment);
            if (!p) {
                std::abort();
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    const std::size_t allocAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    if (posix_memalign(&p, allocAlign, size == 0 ? 1 : size) != 0) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    const std::size_t alignment = static_cast<std::size_t>(align);
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    const std::size_t allocAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    if (posix_memalign(&p, allocAlign, size == 0 ? 1 : size) != 0) {
        return nullptr;
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, nt);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, align, nt);
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        ensureRealAllocators();
    }
    g_realFree(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

#endif // !defined(Q_MOC_RUN) && !PHOSPHOR_LAYER_HAS_SANITIZER

class TestLayerDoD : public QObject
{
    Q_OBJECT

private:
    static SurfaceConfig makeConfig(QScreen* s)
    {
        SurfaceConfig c;
        c.role = Testing::makeToastTopRightRole();
        c.contentItem = std::make_unique<QQuickItem>();
        c.screen = s;
        c.debugName = QStringLiteral("dod");
        return c;
    }

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(QStringLiteral("phosphorlayer.debug=false"));
    }

    void topologyCoordinatorReentrantSelfDetachAttachAndDestroy()
    {
        MockTransport t;
        MockScreenProvider s;
        TopologyCoordinator coord(&s, &t, {0, false});

        QList<int> order;
        TopologyCoordinator::CallbackId selfId = 0;
        TopologyCoordinator::CallbackId pendingDroppedId = 0;
        bool captureStillAliveDuringSelfDetach = false;
        bool captureDestroyedAfterFire = false;

        auto token = std::make_shared<int>(42);
        auto guard = std::shared_ptr<void>(nullptr, [&](void*) {
            captureDestroyedAfterFire = true;
        });

        selfId = coord.attachSyncCallback([&, tok = std::move(token), g = std::move(guard)]() {
            order.append(1);
            coord.detachSyncCallback(selfId);
            // Captures must stay alive until this callback returns.
            captureStillAliveDuringSelfDetach = (*tok == 42 && !captureDestroyedAfterFire);

            // Attach two pending callbacks during fireSync(). Cancel the first
            // before fireSync() finishes.
            pendingDroppedId = coord.attachSyncCallback([&]() {
                order.append(99);
            });
            coord.attachSyncCallback([&]() {
                order.append(3);
            });
            coord.detachSyncCallback(pendingDroppedId);
        });
        coord.attachSyncCallback([&]() {
            order.append(2);
        });

        // Cycle 1: selfId runs, detaches itself, queues callback 3 (does not run yet), then callback 2 runs.
        QSignalSpy done(&coord, &TopologyCoordinator::screensChanged);
        s.emitScreensChanged();
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 2000);
        QCOMPARE(order, QList<int>({1, 2}));
        QVERIFY(captureStillAliveDuringSelfDetach);
        QVERIFY(captureDestroyedAfterFire);

        // Cycle 2: selfId is gone, pendingDroppedId was canceled, callbacks 2 and 3 run in registration order.
        order.clear();
        s.emitScreensChanged();
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 2, 2000);
        QCOMPARE(order, QList<int>({2, 3}));

        // Re-entrant destruction of TopologyCoordinator inside a callback must keep
        // value captures alive until the callback returns.
        auto doomed = std::make_unique<TopologyCoordinator>(&s, &t, TopologyConfig{0, false});
        int secondCallbackRan = 0;
        int observedAfterDestroy = 0;
        auto payload = std::make_shared<int>(777);
        doomed->attachSyncCallback([&, p = std::move(payload)]() {
            doomed.reset();
            observedAfterDestroy = *p;
        });
        doomed->attachSyncCallback([&]() {
            ++secondCallbackRan;
        });
        s.emitScreensChanged();
        QTRY_VERIFY_WITH_TIMEOUT(!doomed, 2000);
        QCOMPARE(observedAfterDestroy, 777);
        QCOMPARE(secondCallbackRan, 0);

        // Callback destructor re-entering detachSyncCallback() during
        // ~TopologyCoordinator() must observe empty, consistent arrays.
        bool dtorReentrantDetachRan = false;
        TopologyCoordinator::CallbackId otherId = 0;
        {
            TopologyCoordinator scopedCoord(&s, &t, {0, false});
            auto dtorGuard = std::shared_ptr<void>(nullptr, [&](void*) {
                dtorReentrantDetachRan = true;
                scopedCoord.detachSyncCallback(otherId);
            });
            scopedCoord.attachSyncCallback([g = std::move(dtorGuard)]() { });
            otherId = scopedCoord.attachSyncCallback([]() { });
        }
        QVERIFY(dtorReentrantDetachRan);

        // Partial compaction (16 callbacks, detach 8) preserves registration order
        // for all surviving callbacks.
        TopologyCoordinator compactCoord(&s, &t, {0, false});
        std::vector<TopologyCoordinator::CallbackId> ids(16);
        QList<int> survived;
        for (int i = 0; i < 16; ++i) {
            ids[static_cast<std::size_t>(i)] = compactCoord.attachSyncCallback([&survived, i]() {
                survived.append(i);
            });
        }
        for (int i = 0; i < 16; i += 2) {
            compactCoord.detachSyncCallback(ids[static_cast<std::size_t>(i)]);
        }
        QSignalSpy compactDone(&compactCoord, &TopologyCoordinator::screensChanged);
        s.emitScreensChanged();
        QTRY_COMPARE_WITH_TIMEOUT(compactDone.count(), 1, 2000);
        QCOMPARE(survived, QList<int>({1, 3, 5, 7, 9, 11, 13, 15}));
    }

    void compositorLostBroadcasterSwapAndPopAndReentrantCleanup()
    {
        bool reentrantRemoveRan = false;
        bool dtorReentrantRemoveRan = false;
        ILayerShellTransport::CompositorLostCookie c2 = 0;
        ILayerShellTransport::CompositorLostCookie c3 = 0;
        ILayerShellTransport::CompositorLostCookie c4 = 0;

        {
            XdgToplevelTransport transport;
            auto removeGuard = std::shared_ptr<void>(nullptr, [&](void*) {
                reentrantRemoveRan = true;
                transport.removeCompositorLostCallback(c3);
            });
            auto dtorGuard = std::shared_ptr<void>(nullptr, [&](void*) {
                dtorReentrantRemoveRan = true;
                transport.removeCompositorLostCallback(c4);
            });

            const auto c1 = transport.addCompositorLostCallback([g = std::move(removeGuard)]() { });
            c2 = transport.addCompositorLostCallback([g = std::move(dtorGuard)]() { });
            c3 = transport.addCompositorLostCallback([]() { });
            c4 = transport.addCompositorLostCallback([]() { });
            QVERIFY(c1 != 0 && c2 != 0 && c3 != 0 && c4 != 0);

            // Removing index 0 triggers swap-and-pop and runs removeGuard outside m_mutex.
            transport.removeCompositorLostCallback(c1);
            QVERIFY(reentrantRemoveRan);
            // Leaving c2 and c4 registered exercises ~CompositorLostBroadcaster() draining outside m_mutex.
        }
        QVERIFY(dtorReentrantRemoveRan);
    }

    void screenSurfaceRegistryExternalDestructionAndAdoptNull()
    {
        MockTransport t;
        MockScreenProvider s;
        SurfaceFactory f(Testing::makeDeps(&t, &s));
        ScreenSurfaceRegistry<> reg(&f, &s);

        const auto screens = s.screens();
        QVERIFY(screens.size() >= 2);

        const auto created = reg.createForAllScreens([&](QScreen* screen) {
            return f.create(makeConfig(screen));
        });
        QCOMPARE(created.size(), screens.size());
        QCOMPARE(reg.surfaces().size(), screens.size());

        // Externally destroy the first surface. surfaces() must drop to the slow
        // filtered path and never expose a dangling pointer.
        Surface* victim = reg.surfaceForScreen(screens.first());
        QVERIFY(victim != nullptr);
        delete victim;
        QCOMPARE(reg.surfaceForScreen(screens.first()), nullptr);
        QCOMPARE(reg.surfaces().size(), screens.size() - 1);

        // syncToScreens() prunes the stale entry and rebuilds a fresh surface.
        reg.syncToScreens([&](QScreen* screen) {
            return f.create(makeConfig(screen));
        });
        QVERIFY(reg.surfaceForScreen(screens.first()) != nullptr);
        QCOMPARE(reg.surfaces().size(), screens.size());

        // adoptSurface(screen, nullptr) schedules deletion on the prior surface and removes the entry.
        QPointer<Surface> prior(reg.surfaceForScreen(screens.first()));
        reg.adoptSurface(screens.first(), nullptr);
        QCOMPARE(reg.surfaceForScreen(screens.first()), nullptr);
        QCOMPARE(reg.surfaces().size(), screens.size() - 1);

        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QVERIFY(prior.isNull());

        // Exercise the > 32 screen QSet spill path in syncToScreens() and
        // re-entrant adoptSurface() inside builder().
        QScreen* realScreen = screens.first();
        int sentinelStorage[35] = {};
        QList<QScreen*> manyScreens;
        manyScreens.reserve(36);
        manyScreens.append(realScreen);
        for (int i = 0; i < 35; ++i) {
            manyScreens.append(reinterpret_cast<QScreen*>(&sentinelStorage[i]));
        }
        s.setScreens(manyScreens);
        ScreenSurfaceRegistry<> manyReg(&f, &s);
        manyReg.syncToScreens([&](QScreen* key) {
            Surface* surf = f.create(makeConfig(realScreen));
            if (key == manyScreens.first()) {
                // Re-entrant adoption inside builder must not create duplicate keys.
                manyReg.adoptSurface(key, surf);
            }
            return surf;
        });
        QCOMPARE(manyReg.surfaces().size(), 36);
        // Drop the last 3 screens while staying above the 32-screen threshold (36 -> 33).
        QList<QScreen*> trimmedScreens = manyScreens.mid(0, 33);
        s.setScreens(trimmedScreens);
        manyReg.syncToScreens([&](QScreen*) {
            return f.create(makeConfig(realScreen));
        });
        QCOMPARE(manyReg.surfaces().size(), 33);
        QCOMPARE(manyReg.surfaceForScreen(manyScreens.last()), nullptr);
        QVERIFY(manyReg.surfaceForScreen(manyScreens.first()) != nullptr);
        manyReg.clear();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_LAYER_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        MockTransport t;
        MockScreenProvider s;
        SurfaceFactory f(Testing::makeDeps(&t, &s));

        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and C/Qt malloc inside libPhosphorLayer.so are intercepted.
        // Stack-allocate TopologyCoordinator so operator new fires only inside
        // libPhosphorLayer.so (for std::make_unique<Impl>).
        {
            ScopedAllocCounter probeNew;
            TopologyCoordinator coord(&s, &t, TopologyConfig{0, false});
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorLayer.so");
            Q_UNUSED(coord);
        }
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString storePath = dir.filePath(QStringLiteral("probe.json"));
            ScopedAllocCounter probeMalloc;
            JsonSurfaceStore store(storePath);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorLayer.so");
            QCOMPARE(store.filePath(), storePath);
        }

        ScreenSurfaceRegistry<> reg(&f, &s);
        const auto built = reg.createForAllScreens([&](QScreen* screen) {
            return f.create(makeConfig(screen));
        });
        QVERIFY(built.size() >= 2);
        QScreen* target = s.screens().last();
        const auto noopBuilder = [&](QScreen* screen) -> Surface* {
            return f.create(makeConfig(screen));
        };

        // Steady-state ScreenSurfaceRegistry::surfaces(), surfaceForScreen(),
        // and no-op syncToScreens() perform zero heap allocations.
        {
            qsizetype sink = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                sink += reg.surfaces().size();
                sink += (reg.surfaceForScreen(target) != nullptr) ? 1 : 0;
                reg.syncToScreens(noopBuilder);
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sink, qsizetype(64) * (built.size() + 1));
        }

        // Steady-state TopologyCoordinator attach/detach within reserved capacity
        // performs zero heap allocations.
        {
            TopologyCoordinator coord(&s, &t, {0, false});
            std::vector<TopologyCoordinator::CallbackId> ids(16);
            for (std::size_t i = 0; i < ids.size(); ++i) {
                ids[i] = coord.attachSyncCallback([](){});
            }
            for (std::size_t i = 0; i < ids.size(); ++i) {
                coord.detachSyncCallback(ids[i]);
            }

            ScopedAllocCounter counter;
            for (int round = 0; round < 16; ++round) {
                for (std::size_t i = 0; i < ids.size(); ++i) {
                    ids[i] = coord.attachSyncCallback([](){});
                }
                for (std::size_t i = 0; i < ids.size(); ++i) {
                    coord.detachSyncCallback(ids[i]);
                }
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
        }
#endif
    }
};

QTEST_MAIN(TestLayerDoD)
#include "test_layer_dod.moc"
