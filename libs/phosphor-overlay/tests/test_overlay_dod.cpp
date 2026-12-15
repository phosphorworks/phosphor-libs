// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorOverlay/PhosphorOverlay.h>

#include <PhosphorLayer/Role.h>
#include <PhosphorShellPatterns/Patterns.h>

#include <QString>
#include <QStringList>
#include <QTest>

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
#define OVERLAY_DOD_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define OVERLAY_DOD_HAS_SANITIZER 1
#else
#define OVERLAY_DOD_HAS_SANITIZER 0
#endif
#else
#define OVERLAY_DOD_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !OVERLAY_DOD_HAS_SANITIZER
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

bool verifyCrossDsoAllocBaseline()
{
    AllocScope baseline;
    PhosphorOverlay::ShellHost probe;
    (void)probe.getOrCreateStateFor(QStringLiteral("probe-screen"));
    QStringList qtProbe;
    qtProbe.reserve(16);
    qtProbe.push_back(QString::number(42));
    baseline.finish();
    if (!probe.hasState(QStringLiteral("probe-screen")) || qtProbe.size() != 1) {
        QTest::qFail("Cross-DSO allocation probe did not execute expected setup", __FILE__, __LINE__);
        return false;
    }
    if (baseline.newCount == 0) {
        QTest::qFail("Cross-DSO allocation counter did not observe operator new", __FILE__, __LINE__);
        return false;
    }
    if (baseline.mallocCount == 0) {
        QTest::qFail("Cross-DSO allocation counter did not observe malloc", __FILE__, __LINE__);
        return false;
    }
    return true;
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
            if (p && total > 0) {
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
    void* ptr = nullptr;
    if (posix_memalign(&ptr, align, size == 0 ? 1 : size) != 0) {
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
    void* ptr = nullptr;
    if (posix_memalign(&ptr, align, size == 0 ? 1 : size) != 0) {
        return nullptr;
    }
    return ptr;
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

using namespace PhosphorOverlay;

class OverlayDodTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void stateLookupAllocs()
    {
#if OVERLAY_DOD_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        if (!verifyCrossDsoAllocBaseline()) {
            return;
        }

        ShellHost host;
        const std::array<QString, 4> ids = {
            QStringLiteral("DP-1"),
            QStringLiteral("DP-2"),
            QStringLiteral("HDMI-A-1"),
            QStringLiteral("eDP-1"),
        };
        for (const QString& id : ids) {
            (void)host.getOrCreateStateFor(id);
        }
        host.markFailure(ids[3]);

        uint64_t hits = 0;
        AllocScope scope;
        for (int i = 0; i < 10000; ++i) {
            const QString& id = ids[static_cast<std::size_t>(i & 3)];
            hits += host.stateFor(id) != nullptr ? 1u : 0u;
            hits += host.hasState(id) ? 1u : 0u;
            hits += host.hasFailure(id) ? 1u : 0u;
        }
        scope.finish();
        QCOMPARE(hits, uint64_t(22500));
        qInfo("DOD stateLookup (10000 lookups): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }

    void storeHandleLookupAllocs()
    {
#if OVERLAY_DOD_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        if (!verifyCrossDsoAllocBaseline()) {
            return;
        }

        ShellHost host;
        const std::array<QString, 4> ids = {
            QStringLiteral("DP-1"),
            QStringLiteral("DP-2"),
            QStringLiteral("HDMI-A-1"),
            QStringLiteral("eDP-1"),
        };
        std::array<ShellHandle, 4> handles{};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            (void)host.getOrCreateStateFor(ids[i]);
            handles[i] = host.handleFor(ids[i]);
        }

        const OverlayShellStore& store = host.store();
        uint64_t hits = 0;
        AllocScope scope;
        for (int i = 0; i < 10000; ++i) {
            const ShellHandle h = handles[static_cast<std::size_t>(i & 3)];
            hits += store.stateFor(h) != nullptr ? 1u : 0u;
            hits += store.isValid(h) ? 1u : 0u;
        }
        scope.finish();
        QCOMPARE(hits, uint64_t(20000));
        qInfo("DOD storeHandleLookup (10000 lookups): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }

    void screenIdsScanAllocs()
    {
#if OVERLAY_DOD_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        if (!verifyCrossDsoAllocBaseline()) {
            return;
        }

        ShellHost host;
        host.getOrCreateStateFor(QStringLiteral("DP-1"));
        host.getOrCreateStateFor(QStringLiteral("DP-2"));
        host.getOrCreateStateFor(QStringLiteral("HDMI-A-1"));
        host.getOrCreateStateFor(QStringLiteral("eDP-1"));
        host.markFailure(QStringLiteral("DP-2"));
        host.markFailure(QStringLiteral("eDP-1"));
        QCOMPARE(host.screenIds().size(), 4);
        QCOMPARE(host.failureScreenIds().size(), 2);

        uint64_t count = 0;
        AllocScope scope;
        for (int i = 0; i < 1000; ++i) {
            count += static_cast<uint64_t>(host.screenIds().size());
            count += static_cast<uint64_t>(host.failureScreenIds().size());
        }
        scope.finish();
        QCOMPARE(count, uint64_t(6000));
        qInfo("DOD screenIdsScan (1000 scans): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(0));
#endif
    }

    void makePerInstanceRoleAllocs()
    {
#if OVERLAY_DOD_HAS_SANITIZER
        QSKIP("Allocation counter disabled under sanitizer");
#else
        if (!verifyCrossDsoAllocBaseline()) {
            return;
        }

        const auto base = PhosphorShellPatterns::Hud().withScopePrefix(QStringLiteral("phosphor-overlay"));
        const QString screenId = QStringLiteral("DP-1");
        uint64_t totalLen = 0;
        AllocScope scope;
        for (quint64 i = 0; i < 1000; ++i) {
            const auto role = makePerInstanceRole(base, screenId, i);
            totalLen += static_cast<uint64_t>(role.scopePrefix.size());
        }
        scope.finish();
        QVERIFY(totalLen > 20000);
        qInfo("DOD makePerInstanceRole (1000 calls): new=%llu malloc=%llu bytes=%llu",
              static_cast<unsigned long long>(scope.newCount), static_cast<unsigned long long>(scope.mallocCount),
              static_cast<unsigned long long>(scope.bytes));
        QCOMPARE(scope.totalCount, uint64_t(1000));
#endif
    }
};

QTEST_GUILESS_MAIN(OverlayDodTest)
#include "test_overlay_dod.moc"
