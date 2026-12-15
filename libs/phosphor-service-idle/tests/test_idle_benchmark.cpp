// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorServiceIdle/IdleService.h>
#include <PhosphorServiceIdle/IdleStore.h>

#include <QTest>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define IDLE_BENCH_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define IDLE_BENCH_HAS_SANITIZER 1
#else
#define IDLE_BENCH_HAS_SANITIZER 0
#endif
#else
#define IDLE_BENCH_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !IDLE_BENCH_HAS_SANITIZER
#include <dlfcn.h>

namespace {

thread_local bool t_countAllocs = false;
thread_local uint64_t t_newCount = 0;
thread_local uint64_t t_mallocCount = 0;
thread_local uint64_t t_allocBytes = 0;

struct AllocScope
{
    uint64_t newCount = 0;
    uint64_t mallocCount = 0;
    uint64_t totalCount = 0;
    uint64_t bytes = 0;

    AllocScope()
    {
        t_newCount = 0;
        t_mallocCount = 0;
        t_allocBytes = 0;
        t_countAllocs = true;
    }

    ~AllocScope()
    {
        t_countAllocs = false;
    }

    void finish()
    {
        t_countAllocs = false;
        newCount = t_newCount;
        mallocCount = t_mallocCount;
        totalCount = t_newCount + t_mallocCount;
        bytes = t_allocBytes;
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
std::atomic<int> g_initState{0};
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
        t_allocBytes += size;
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
        t_allocBytes += nmemb * size;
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
            t_allocBytes += size;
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
        t_allocBytes += size;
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
        t_allocBytes += size;
    }
    void* ptr = g_realMalloc(size == 0 ? 1 : size);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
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
        t_allocBytes += size;
    }
    return g_realMalloc(size == 0 ? 1 : size);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return ::operator new(size, std::nothrow);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t alignment)
{
    const std::size_t align = std::max(static_cast<std::size_t>(alignment), sizeof(void*));
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, align);
            if (!p) {
                std::abort();
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
        t_allocBytes += size;
    }
    const std::size_t allocSize = size == 0 ? align : ((size + align - 1) / align) * align;
    void* ptr = std::aligned_alloc(align, allocSize);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t alignment)
{
    return ::operator new(size, alignment);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t alignment,
                                                          const std::nothrow_t&) noexcept
{
    const std::size_t align = std::max(static_cast<std::size_t>(alignment), sizeof(void*));
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, align);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
        t_allocBytes += size;
    }
    const std::size_t allocSize = size == 0 ? align : ((size + align - 1) / align) * align;
    return std::aligned_alloc(align, allocSize);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t alignment,
                                                            const std::nothrow_t&) noexcept
{
    return ::operator new(size, alignment, std::nothrow);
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

__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}
#endif

namespace {

QVariantMap makeStage(const QString& name, int timeoutMs)
{
    QVariantMap map;
    map.insert(PhosphorServiceIdle::StageKey::Name, name);
    map.insert(PhosphorServiceIdle::StageKey::TimeoutMs, timeoutMs);
    return map;
}

#if !defined(Q_MOC_RUN) && !IDLE_BENCH_HAS_SANITIZER
void verifyCrossDsoAllocBaseline()
{
    AllocScope baseline;
    PhosphorServiceIdle::IdleService probe;
    QVariantList qtProbe;
    qtProbe.reserve(16);
    qtProbe.push_back(QString::number(42));
    baseline.finish();
    QVERIFY(!probe.isIdle());
    QCOMPARE(qtProbe.size(), 1);
    QVERIFY2(baseline.newCount > 0, "Cross-DSO allocation counter did not observe operator new");
    QVERIFY2(baseline.mallocCount > 0, "Cross-DSO allocation counter did not observe malloc");
}
#endif

} // namespace

using namespace PhosphorServiceIdle;

class IdleBenchmarkTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void serviceStagesReadBurst()
    {
        IdleService service;
        service.setStages({makeStage(QStringLiteral("dim"), 300000), makeStage(QStringLiteral("lock"), 600000),
                           makeStage(QStringLiteral("off"), 900000)});

        uint64_t totalCount = 0;
        QBENCHMARK {
            for (int i = 0; i < 1000; ++i) {
                const QVariantList list = service.stages();
                totalCount += static_cast<uint64_t>(list.size());
            }
        }
        QVERIFY(totalCount >= 3000 && (totalCount % 3000) == 0);
    }

    void serviceStagesReadAllocs()
    {
#if IDLE_BENCH_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        verifyCrossDsoAllocBaseline();

        IdleService service;
        service.setStages({makeStage(QStringLiteral("dim"), 300000), makeStage(QStringLiteral("lock"), 600000),
                           makeStage(QStringLiteral("off"), 900000)});
        // Warm up once.
        QCOMPARE(service.stages().size(), 3);

        uint64_t totalCount = 0;
        AllocScope scope;
        for (int i = 0; i < 1000; ++i) {
            const QVariantList list = service.stages();
            totalCount += static_cast<uint64_t>(list.size());
        }
        scope.finish();
        QCOMPARE(totalCount, uint64_t(3000));
        qInfo("BENCH serviceStagesRead (1000 reads): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }

    void serviceInhibitReleaseBurst()
    {
        IdleService service;
        // Hold one base cookie so steady-state nested inhibit/release does not
        // tear down Wayland sources on every iteration.
        const int base = service.inhibit();
        uint64_t releasedCount = 0;
        QBENCHMARK {
            for (int i = 0; i < 1000; ++i) {
                const int c = service.inhibit();
                if (service.release(c)) {
                    ++releasedCount;
                }
            }
        }
        QVERIFY(service.release(base));
        QVERIFY(releasedCount >= 1000 && (releasedCount % 1000) == 0);
    }

    void serviceInhibitReleaseAllocs()
    {
#if IDLE_BENCH_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        verifyCrossDsoAllocBaseline();

        IdleService service;
        const int base = service.inhibit();
        // Warm up one nested cycle.
        {
            const int w = service.inhibit();
            QVERIFY(service.release(w));
        }

        uint64_t releasedCount = 0;
        AllocScope scope;
        for (int i = 0; i < 1000; ++i) {
            const int c = service.inhibit();
            if (service.release(c)) {
                ++releasedCount;
            }
        }
        scope.finish();
        QVERIFY(service.release(base));
        QCOMPARE(releasedCount, uint64_t(1000));
        qInfo("BENCH serviceInhibitRelease (1000 cycles): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }

    void serviceGetterScanBurst()
    {
        IdleService service;
        service.setStages({makeStage(QStringLiteral("dim"), 300000), makeStage(QStringLiteral("lock"), 600000)});
        uint64_t acc = 0;
        QBENCHMARK {
            for (int i = 0; i < 10000; ++i) {
                acc += static_cast<uint64_t>(service.currentStage());
                acc += service.isIdle() ? 1u : 0u;
                acc += service.isInhibited() ? 1u : 0u;
            }
        }
        QCOMPARE(acc, uint64_t(0));
    }

    void storeGetterScanBurst()
    {
        std::array<IdleStore, 4> stores;
        const std::array<IdleStageSpec, 2> ladder = {{
            {QStringLiteral("dim"), 300000},
            {QStringLiteral("lock"), 600000},
        }};
        // Slot 0: active (0)
        // Slot 1: stage 1 idle (currentStage=1, isIdle=1 -> 2)
        const uint64_t g1 = stores[1].setStages(ladder).ladderGeneration;
        QVERIFY(stores[1].onStageIdled(g1, 0).accepted);
        // Slot 2: stage 2 idle (currentStage=2, isIdle=1 -> 3)
        const uint64_t g2 = stores[2].setStages(ladder).ladderGeneration;
        QVERIFY(stores[2].onStageIdled(g2, 1).accepted);
        // Slot 3: inhibited (isInhibited=1 -> 1)
        QVERIFY(stores[3].inhibit().accepted);

        const IdleStore* volatile storesPtr = stores.data();
        const uint64_t expectedPerIter = 2500u * (0u + 2u + 3u + 1u);
        uint64_t lastAcc = 0;
        QBENCHMARK {
            uint64_t acc = 0;
            const IdleStore* base = storesPtr;
            for (int i = 0; i < 10000; ++i) {
                const IdleStore& store = base[i & 3];
                acc += static_cast<uint64_t>(store.currentStage());
                acc += store.isIdle() ? 1u : 0u;
                acc += store.isInhibited() ? 1u : 0u;
            }
            lastAcc = acc;
        }
        QCOMPARE(lastAcc, expectedPerIter);
    }

    void storeInhibitReleaseBurst()
    {
        IdleStore store;
        const IdleInhibitResult base = store.inhibit();
        QVERIFY(base.accepted);
        uint64_t releasedCount = 0;
        QBENCHMARK {
            for (int i = 0; i < 1000; ++i) {
                const IdleInhibitResult res = store.inhibit();
                if (store.release(res.handle).accepted) {
                    ++releasedCount;
                }
            }
        }
        QVERIFY(store.release(base.handle).accepted);
        QVERIFY(releasedCount >= 1000 && (releasedCount % 1000) == 0);
    }

    void storeInhibitReleaseAllocs()
    {
#if IDLE_BENCH_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        verifyCrossDsoAllocBaseline();

        IdleStore store;
        const IdleInhibitResult base = store.inhibit();
        QVERIFY(base.accepted);
        // Warm up slot capacity once.
        {
            const IdleInhibitResult w = store.inhibit();
            QVERIFY(store.release(w.handle).accepted);
        }

        uint64_t releasedCount = 0;
        AllocScope scope;
        for (int i = 0; i < 1000; ++i) {
            const IdleInhibitResult res = store.inhibit();
            if (store.release(res.handle).accepted) {
                ++releasedCount;
            }
        }
        scope.finish();
        QVERIFY(store.release(base.handle).accepted);
        QCOMPARE(releasedCount, uint64_t(1000));
        qInfo("BENCH storeInhibitRelease (1000 cycles): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }

    void storeLadderCycleBurst()
    {
        IdleStore store;
        const std::array<IdleStageSpec, 3> ladder = {{
            {QStringLiteral("dim"), 300000},
            {QStringLiteral("lock"), 600000},
            {QStringLiteral("off"), 900000},
        }};
        const uint64_t gen = store.setStages(ladder).ladderGeneration;

        uint64_t cycles = 0;
        QBENCHMARK {
            for (int i = 0; i < 1000; ++i) {
                const auto s1 = store.onStageIdled(gen, 0);
                const auto s2 = store.onStageIdled(gen, 1);
                const auto s3 = store.onStageIdled(gen, 2);
                const auto res = store.onResumed(gen);
                if (s1.accepted && s2.accepted && s3.accepted && res.accepted) {
                    ++cycles;
                }
            }
        }
        QVERIFY(cycles >= 1000 && (cycles % 1000) == 0);
    }

    void storeLadderCycleAllocs()
    {
#if IDLE_BENCH_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        verifyCrossDsoAllocBaseline();

        IdleStore store;
        const std::array<IdleStageSpec, 3> ladder = {
            { {QStringLiteral("dim"), 300000},
              {QStringLiteral("lock"), 600000},
              {QStringLiteral("off"), 900000},
            }};
        const uint64_t gen = store.setStages(ladder).ladderGeneration;

        uint64_t cycles = 0;
        AllocScope scope;
        for (int i = 0; i < 1000; ++i) {
            const auto s1 = store.onStageIdled(gen, 0);
            const auto s2 = store.onStageIdled(gen, 1);
            const auto s3 = store.onStageIdled(gen, 2);
            const auto res = store.onResumed(gen);
            if (s1.accepted && s2.accepted && s3.accepted && res.accepted) {
                ++cycles;
            }
        }
        scope.finish();
        QCOMPARE(cycles, uint64_t(1000));
        qInfo("BENCH storeLadderCycle (1000 cycles): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }
};

QTEST_GUILESS_MAIN(IdleBenchmarkTest)
#include "test_idle_benchmark.moc"
