// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorProtocol/AutotileTypes.h>
#include <PhosphorProtocol/BridgeTypes.h>
#include <PhosphorProtocol/ClientHelpers.h>
#include <PhosphorProtocol/DragTypes.h>
#include <PhosphorProtocol/Registration.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/WindowTypeEnum.h>
#include <PhosphorProtocol/WindowTypes.h>

#include <QByteArray>
#include <QString>
#include <QStringView>
#include <QTest>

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
#define PHOSPHOR_PROTOCOL_ALLOC_INTERPOSE 1
#endif
#else
#define PHOSPHOR_PROTOCOL_ALLOC_INTERPOSE 1
#endif
#endif

#if defined(PHOSPHOR_PROTOCOL_ALLOC_INTERPOSE)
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

using namespace PhosphorProtocol;

class TestProtocolDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void toWireStringAndFromView_zeroAllocations()
    {
        static constexpr DragBypassReason all[DragBypassReasonCount] = {
            DragBypassReason::None,
            DragBypassReason::EngineOwnedScreen,
            DragBypassReason::SnappingDisabled,
            DragBypassReason::ContextDisabled,
            DragBypassReason::LayoutSuppressed,
        };

        // Warmup and round-trip parity check.
        for (const DragBypassReason r : all) {
            const QString wire = toWireString(r);
            QCOMPARE(bypassReasonFromWireString(QStringView(wire)), r);
            QCOMPARE(bypassReasonFromWireString(wire), r);
        }

        const QString known[DragBypassReasonCount] = {
            QString(),
            QStringLiteral("autotile_screen"),
            QStringLiteral("snapping_disabled"),
            QStringLiteral("context_disabled"),
            QStringLiteral("layout_suppressed"),
        };

        ScopedAllocCounter counter;
        for (int iter = 0; iter < 64; ++iter) {
            for (int i = 0; i < DragBypassReasonCount; ++i) {
                const QString wire = toWireString(all[i]);
                QCOMPARE(wire, known[i]);
                QCOMPARE(bypassReasonFromWireString(QStringView(wire)), all[i]);
                QCOMPARE(bypassReasonFromWireString(wire), all[i]);
            }
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void envSwitchEnabled_zeroAllocationsAndWhitespaceParity()
    {
        constexpr const char* kVar = "PHOSPHOR_DOD_TEST_SWITCH";
        qunsetenv(kVar);
        QVERIFY(!Service::envSwitchEnabled(kVar));
        QVERIFY(Service::envSwitchEnabledByDefault(kVar));
        QVERIFY(!Service::envSwitchEnabled(nullptr));
        QVERIFY(Service::envSwitchEnabledByDefault(nullptr));

        qputenv(kVar, QByteArrayLiteral(" 0\t\r\n"));
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                QVERIFY(!Service::envSwitchEnabled(kVar));
                QVERIFY(!Service::envSwitchEnabledByDefault(kVar));
            }
            QCOMPARE(counter.allocations(), std::uint64_t{0});
        }

        qputenv(kVar, QByteArrayLiteral(" 1 "));
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                QVERIFY(Service::envSwitchEnabled(kVar));
                QVERIFY(Service::envSwitchEnabledByDefault(kVar));
            }
            QCOMPARE(counter.allocations(), std::uint64_t{0});
        }

        qputenv(kVar, QByteArrayLiteral("00"));
        QVERIFY(Service::envSwitchEnabled(kVar));
        QVERIFY(Service::envSwitchEnabledByDefault(kVar));

        qputenv(kVar, QByteArrayLiteral(""));
        QVERIFY(Service::envSwitchEnabled(kVar));
        QVERIFY(Service::envSwitchEnabledByDefault(kVar));

        qunsetenv(kVar);
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                QVERIFY(!Service::envSwitchEnabled(kVar));
                QVERIFY(Service::envSwitchEnabledByDefault(kVar));
            }
            QCOMPARE(counter.allocations(), std::uint64_t{0});
        }
    }

    void daemonClient_zeroAllocationsAndConstantsMatch()
    {
        const auto warm = daemonClient();
        QCOMPARE(warm.service(), QString(Service::Name));
        QCOMPARE(warm.objectPath(), QString(Service::ObjectPath));

        ScopedAllocCounter counter;
        for (int i = 0; i < 64; ++i) {
            const auto client = daemonClient();
            QCOMPARE(client.service(), Service::Name);
            QCOMPARE(client.objectPath(), Service::ObjectPath);
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void registerWireTypes_repeatZeroAllocations()
    {
        registerWireTypes();
        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            registerWireTypes();
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }

    void validationError_validPayloadsZeroAllocations()
    {
        TileRequestEntry tile;
        tile.windowId = QStringLiteral("org.example.app|uuid-1");
        tile.screenId = QStringLiteral("DP-1/vs:0");
        tile.x = 10;
        tile.y = 20;
        tile.width = 1280;
        tile.height = 720;
        tile.stacking = QStringLiteral("firstOnTop");
        tile.scrollEdge = QStringLiteral("left");

        DragPolicy policy;
        policy.screenId = QStringLiteral("DP-1/vs:0");
        policy.bypassReason = DragBypassReason::EngineOwnedScreen;

        DragOutcome outcome;
        outcome.action = DragOutcome::ApplySnap;
        outcome.windowId = tile.windowId;
        outcome.zoneId = QStringLiteral("zone-1");
        outcome.width = 1280;
        outcome.height = 720;

        BridgeRegistrationResult reg;
        reg.apiVersion = QStringLiteral("11");
        reg.bridgeName = QStringLiteral("compositor");
        reg.sessionId = QStringLiteral("session-1");

        WindowGeometryEntry geom = WindowGeometryEntry::fromRect(tile.windowId, QRect(0, 0, 800, 600), tile.screenId);
        WindowStateEntry state;
        state.windowId = tile.windowId;

        OutputSettleRow row;
        row.windowId = tile.windowId;
        row.screenId = tile.screenId;

        OutputSettleVerdict verdict;
        verdict.windowId = tile.windowId;
        verdict.verdict = OutputSettleVerdict::Readopt;

        ScopedAllocCounter counter;
        for (int i = 0; i < 64; ++i) {
            QVERIFY(tile.validationError().isEmpty());
            QVERIFY(policy.validationError().isEmpty());
            QVERIFY(outcome.validationError().isEmpty());
            QVERIFY(reg.validationError().isEmpty());
            QVERIFY(geom.validationError().isEmpty());
            QVERIFY(state.validationError().isEmpty());
            QVERIFY(row.validationError().isEmpty());
            QVERIFY(verdict.validationError().isEmpty());
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});

        // BridgeRegistrationResult apiVersion edge cases.
        reg.apiVersion = QStringLiteral("-2147483648");
        QVERIFY(reg.validationError().isEmpty());
        reg.apiVersion = QStringLiteral("+11");
        QVERIFY(reg.validationError().isEmpty());
        reg.apiVersion = QStringLiteral(" 11 ");
        QVERIFY(reg.validationError().isEmpty());
        reg.apiVersion = QStringLiteral("99999999999999999999");
        QVERIFY(!reg.validationError().isEmpty());
        reg.apiVersion = QStringLiteral("abc");
        QVERIFY(!reg.validationError().isEmpty());
        reg.apiVersion = QStringLiteral("-");
        QVERIFY(!reg.validationError().isEmpty());
        reg.sessionId = QStringLiteral("REJECTED");
        QVERIFY(reg.validationError().isEmpty());
    }

    void windowTypeStringRoundTrip_zeroAllocations()
    {
        ScopedAllocCounter counter;
        for (int iter = 0; iter < 32; ++iter) {
            for (int v = windowTypeMinValue; v <= windowTypeMaxValue; ++v) {
                const auto wt = static_cast<WindowType>(v);
                const QString s = windowTypeToString(wt);
                QCOMPARE(windowTypeFromString(s), std::optional<WindowType>(wt));
            }
        }
        QCOMPARE(counter.allocations(), std::uint64_t{0});
    }
};

QTEST_GUILESS_MAIN(TestProtocolDoD)
#include "test_protocol_dod.moc"
