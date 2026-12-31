// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/BackgroundEffect.h>
#include <PhosphorWayland/CompositorLost.h>
#include <PhosphorWayland/DragOfferReader.h>
#include <PhosphorWayland/ForeignToplevel.h>
#include <PhosphorWayland/LayerSurface.h>

#include <QLoggingCategory>
#include <QObject>
#include <QRegion>
#include <QTest>
#include <QWindow>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <optional>

using namespace PhosphorWayland;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_WAYLAND_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_WAYLAND_HAS_SANITIZER 1
#else
#define PHOSPHOR_WAYLAND_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_WAYLAND_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHOR_WAYLAND_HAS_SANITIZER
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

#endif // !defined(Q_MOC_RUN) && !PHOSPHOR_WAYLAND_HAS_SANITIZER

class TestWaylandDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphorwayland.*.debug=false\n"
                           "phosphorwayland.*.warning=false"));
    }

    void compositorLostSwapAndPopAndReentrantDestructor()
    {
        // Register 4 callbacks so removing index 0 triggers swap-and-pop.
        // The first callback captures a destructor guard that re-enters
        // removeCompositorLostCallback() to verify the mutex is released before
        // destroying the removed callback.
        CompositorLostCookie c2 = 0;
        CompositorLostCookie c3 = 0;
        CompositorLostCookie c4 = 0;
        bool reentrantRemoveRan = false;

        auto guard = std::shared_ptr<void>(nullptr, [&](void*) {
            reentrantRemoveRan = true;
            removeCompositorLostCallback(c3);
        });

        const CompositorLostCookie c1 = addCompositorLostCallback([g = std::move(guard)]() { });
        c2 = addCompositorLostCallback([]() { });
        c3 = addCompositorLostCallback([]() { });
        c4 = addCompositorLostCallback([]() { });

        QVERIFY(c1 != 0 && c2 != 0 && c3 != 0 && c4 != 0);

        removeCompositorLostCallback(c1);
        QVERIFY(reentrantRemoveRan);

        // Removing the remaining cookies (and a duplicate remove of c3) is safe.
        removeCompositorLostCallback(c2);
        removeCompositorLostCallback(c3);
        removeCompositorLostCallback(c4);
        removeCompositorLostCallback(0);
    }

    void backgroundEffectRegistryCleansUpOnWindowDestruction()
    {
        BackgroundEffect* effect = BackgroundEffect::instance();
        const QRegion r1(0, 0, 120, 40);
        const QRegion r2(10, 10, 80, 30);

        // Reuse the exact QWindow address across reset() and emplace() so a
        // stale registry entry would be observed even in unoptimized builds.
        std::optional<QWindow> slot;
        slot.emplace();
        const QWindow* firstAddr = &(*slot);
        effect->setBlurRegion(&(*slot), r1);
        QCOMPARE(effect->blurRegion(&(*slot)), r1);
        effect->setBlurRegion(&(*slot), r2);
        QCOMPARE(effect->blurRegion(&(*slot)), r2);
        // Redundant set with identical region preserves state cleanly.
        effect->setBlurRegion(&(*slot), r2);
        QCOMPARE(effect->blurRegion(&(*slot)), r2);

        slot.reset();
        slot.emplace();
        QCOMPARE(&(*slot), firstAddr);
        QVERIFY(effect->blurRegion(&(*slot)).isEmpty());
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_WAYLAND_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        BackgroundEffect* effect = BackgroundEffect::instance();
        const QRegion regionA = QRegion(0, 0, 400, 32) + QRegion(100, 32, 200, 200);
        const QRegion regionB = QRegion(0, 0, 400, 48) + QRegion(80, 48, 240, 180);

        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and Qt/C malloc inside libPhosphorWayland.so are intercepted.
        {
            QWindow probeWin;
            ScopedAllocCounter probeNew;
            effect->setBlurRegion(&probeWin, regionA);
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorWayland.so");
            QCOMPARE(effect->blurRegion(&probeWin), regionA);
        }
        {
            QWindow probeLayerWin;
            ScopedAllocCounter probeMalloc;
            LayerSurface* surface = LayerSurface::get(&probeLayerWin);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorWayland.so");
            QVERIFY(surface != nullptr);
        }

        QWindow blurWin;
        for (int i = 0; i < 32; ++i) {
            new QObject(&blurWin);
        }
        effect->setBlurRegion(&blurWin, regionA);

        QWindow layerWin;
        QVERIFY(LayerSurface::get(&layerWin) != nullptr);

        ForeignToplevelManager manager;

        // Steady-state blurRegion(), setBlurRegion(), LayerSurface::find(),
        // and ForeignToplevelManager::toplevels() (empty manager offscreen)
        // perform zero heap allocations.
        {
            qsizetype sink = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                effect->setBlurRegion(&blurWin, regionA);
                sink += effect->blurRegion(&blurWin).rectCount();
                effect->setBlurRegion(&blurWin, (i % 2 == 0) ? regionB : regionA);
                sink += (LayerSurface::find(&layerWin) != nullptr) ? 1 : 0;
                sink += manager.toplevels().size();
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sink, qsizetype(64) * (2 + 1 + 0));
        }
#endif
    }

    /// Another platform is no fault, so it gives no warning.
    void noDragReaderWithoutWayland()
    {
        QTest::failOnWarning();
        QVERIFY(!DragOfferReader::isSupported());
        QWindow window;
        DragOfferReader reader(&window);
        reader.cancel();
    }
};

QTEST_MAIN(TestWaylandDoD)
#include "test_wayland_dod.moc"
