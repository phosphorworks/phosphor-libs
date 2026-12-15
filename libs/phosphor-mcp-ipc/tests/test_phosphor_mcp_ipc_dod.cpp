// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorMcpIpc/McpIpcManifest.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_LEAK__)                        \
    || defined(__SANITIZE_UNDEFINED__)
#define PHOSPHORMCPIPC_DOD_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define PHOSPHORMCPIPC_DOD_HAS_SANITIZER 1
#else
#define PHOSPHORMCPIPC_DOD_HAS_SANITIZER 0
#endif
#else
#define PHOSPHORMCPIPC_DOD_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHORMCPIPC_DOD_HAS_SANITIZER
#include <dlfcn.h>

namespace {

// Thread-local counters keep background QTest watchdog threads out of
// AllocScope counts.
thread_local int t_allocDepth = 0;
thread_local std::uint64_t t_newCalls = 0;
thread_local std::uint64_t t_mallocCalls = 0;

struct AllocSnapshot
{
    std::uint64_t newCalls = 0;
    std::uint64_t mallocCalls = 0;

    [[nodiscard]] std::uint64_t totalAllocs() const noexcept
    {
        return newCalls + mallocCalls;
    }
};

struct AllocScope
{
    AllocScope() noexcept
    {
        if (t_allocDepth == 0) {
            t_newCalls = 0;
            t_mallocCalls = 0;
        }
        ++t_allocDepth;
    }

    ~AllocScope() noexcept
    {
        --t_allocDepth;
    }

    AllocScope(const AllocScope&) = delete;
    AllocScope& operator=(const AllocScope&) = delete;

    [[nodiscard]] AllocSnapshot snapshot() const noexcept
    {
        return {t_newCalls, t_mallocCalls};
    }
};

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using ReallocArrayFn = void* (*)(void*, std::size_t, std::size_t);
using PosixMemalignFn = int (*)(void**, std::size_t, std::size_t);
using AlignedAllocFn = void* (*)(std::size_t, std::size_t);
using MemalignFn = void* (*)(std::size_t, std::size_t);
using FreeFn = void (*)(void*);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
ReallocArrayFn g_realReallocArray = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;
MemalignFn g_realMemalign = nullptr;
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
        const std::size_t pad = (rem == 0) ? 0 : (alignment - rem);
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
        g_realReallocArray = reinterpret_cast<ReallocArrayFn>(dlsym(RTLD_NEXT, "reallocarray"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        g_realMemalign = reinterpret_cast<MemalignFn>(dlsym(RTLD_NEXT, "memalign"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        t_resolving = false;
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realPosixMemalign || !g_realFree) {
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

void* allocUnaligned(std::size_t size) noexcept
{
    if (size == 0) {
        size = 1;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_newCalls;
    }
    return g_realMalloc(size);
}

void* allocAligned(std::size_t size, std::align_val_t alignVal) noexcept
{
    if (size == 0) {
        size = 1;
    }
    const std::size_t alignment = std::max(static_cast<std::size_t>(alignVal), sizeof(void*));
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_newCalls;
    }
    void* ptr = nullptr;
    const int rc = g_realPosixMemalign(&ptr, alignment, size);
    return (rc == 0) ? ptr : nullptr;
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
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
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
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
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
    if (ptr && isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (t_allocDepth > 0) {
            ++t_mallocCalls;
        }
        void* fresh = g_realMalloc(size);
        if (fresh) {
            const auto avail = static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf))
                                                        - static_cast<const unsigned char*>(ptr));
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_allocDepth > 0 && size > 0) {
        ++t_mallocCalls;
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void* reallocarray(void* ptr, std::size_t nmemb, std::size_t size) noexcept
{
    if (nmemb != 0 && size > (~std::size_t{0}) / nmemb) {
        errno = ENOMEM;
        return nullptr;
    }
    const std::size_t total = nmemb * size;
    if (g_initState.load(std::memory_order_acquire) != 2 || (ptr && isBootstrapPtr(ptr)) || !g_realReallocArray) {
        return realloc(ptr, total);
    }
    if (t_allocDepth > 0 && total > 0) {
        ++t_mallocCalls;
    }
    return g_realReallocArray(ptr, nmemb, size);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, std::size_t alignment,
                                                          std::size_t size) noexcept
{
    if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
        return EINVAL;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, alignment);
            if (!p) {
                return ENOMEM;
            }
            *memptr = p;
            return 0;
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
    }
    return g_realPosixMemalign(memptr, alignment, size);
}

__attribute__((visibility("default"))) void* aligned_alloc(std::size_t alignment, std::size_t size) noexcept
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        errno = EINVAL;
        return nullptr;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
    }
    if (g_realAlignedAlloc) {
        return g_realAlignedAlloc(alignment, size);
    }
    void* ptr = nullptr;
    const std::size_t a = std::max(alignment, sizeof(void*));
    return (g_realPosixMemalign(&ptr, a, size) == 0) ? ptr : nullptr;
}

__attribute__((visibility("default"))) void* memalign(std::size_t alignment, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
    }
    if (g_realMemalign) {
        return g_realMemalign(alignment, size);
    }
    void* ptr = nullptr;
    const std::size_t a = std::max(alignment, sizeof(void*));
    return (g_realPosixMemalign(&ptr, a, size) == 0) ? ptr : nullptr;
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
    void* ptr = allocUnaligned(size);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    void* ptr = allocAligned(size, align);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return allocUnaligned(size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    return allocAligned(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, nt);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, align, nt);
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}
#endif // !defined(Q_MOC_RUN) && !PHOSPHORMCPIPC_DOD_HAS_SANITIZER

using namespace PhosphorMcpIpc;

namespace {

McpIpcManifest makeValidManifest(int toolCount, int paramCount = 3)
{
    McpIpcManifest manifest;
    manifest.tools.reserve(toolCount);
    QStringList params;
    params.reserve(paramCount);
    for (int p = 0; p < paramCount; ++p) {
        params.append(QStringLiteral("param_%1").arg(p));
    }
    for (int i = 0; i < toolCount; ++i) {
        McpIpcManifestTool tool;
        tool.target = QStringLiteral("pane");
        tool.method = QStringLiteral("op_%1").arg(i);
        tool.name = QStringLiteral("pane_op_%1").arg(i);
        tool.title = QStringLiteral("Op %1").arg(i);
        tool.description = QStringLiteral("Run operation %1.").arg(i);
        tool.params = params;
        manifest.tools.append(std::move(tool));
    }
    return manifest;
}

} // namespace

class McpIpcDodTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void manifestSpillPastInlineBounds()
    {
        // Spill past the 32-tool inline bound in both problem() and parse().
        McpIpcManifest large = makeValidManifest(48, 3);
        QCOMPARE(large.problem(), QString());

        // Duplicate tool name past index 32 is caught after spill.
        large.tools[45].name = large.tools[5].name;
        QVERIFY(large.problem().contains(QStringLiteral("another tool is named")));

        // Duplicate parameter past 32 parameters triggers QSet spill in toolProblem().
        McpIpcManifest manyParams = makeValidManifest(1, 40);
        QCOMPARE(manyParams.problem(), QString());
        (*manyParams.tools[0].params)[38] = manyParams.tools[0].params->at(4);
        QVERIFY(manyParams.problem().contains(QStringLiteral("twice")));

        // Round-trip JSON parse of 48 tools with duplicate detection past 32.
        QJsonArray arr;
        for (int i = 0; i < 48; ++i) {
            QJsonObject obj;
            obj.insert(QLatin1StringView("call"), QStringLiteral("pane.op_%1").arg(i));
            obj.insert(QLatin1StringView("name"), QStringLiteral("pane_op_%1").arg(i));
            obj.insert(QLatin1StringView("description"), QStringLiteral("Op %1").arg(i));
            arr.append(obj);
        }
        QJsonObject root;
        root.insert(QLatin1StringView("tools"), arr);
        QString error;
        const auto parsed = McpIpcManifest::parse(QJsonDocument(root).toJson(QJsonDocument::Compact), &error);
        QVERIFY2(parsed.has_value(), qPrintable(error));
        QCOMPARE(parsed->tools.size(), 48);

        QJsonObject dup = arr.at(40).toObject();
        dup.insert(QLatin1StringView("name"), QStringLiteral("pane_op_3"));
        arr[40] = dup;
        root.insert(QLatin1StringView("tools"), arr);
        QVERIFY(!McpIpcManifest::parse(QJsonDocument(root).toJson(QJsonDocument::Compact), &error).has_value());
        QVERIFY(error.contains(QStringLiteral("another tool is named")));
    }

    void manifestProblemZeroAllocWithinInlineCap()
    {
#if PHOSPHORMCPIPC_DOD_HAS_SANITIZER
        QSKIP("Custom allocator interposition is disabled under sanitizers");
#else
        // Positive cross-DSO probes verify allocator interposition.
        // QObject allocates QObjectPrivate via operator new inside libQt6Core.so.
        // QByteArray::reserve allocates via malloc inside libQt6Core.so.
        {
            AllocSnapshot snap;
            {
                AllocScope probe;
                QObject obj;
                QByteArray bytes;
                bytes.reserve(256);
                bytes.append('x');
                snap = probe.snapshot();
            }
            QVERIFY2(snap.newCalls > 0, "Cross-DSO operator new interposition did not trigger");
            QVERIFY2(snap.mallocCalls > 0, "Cross-DSO malloc interposition did not trigger");
        }

        // Validating a manifest of up to 32 tools with up to 32 params each
        // performs 0 heap allocations.
        {
            const McpIpcManifest manifest = makeValidManifest(32, 32);
            int okCount = 0;
            AllocSnapshot snap;
            {
                AllocScope scope;
                for (int i = 0; i < 1000; ++i) {
                    okCount += manifest.problem().isEmpty() ? 1 : 0;
                }
                snap = scope.snapshot();
            }
            QCOMPARE(okCount, 1000);
            QCOMPARE(snap.totalAllocs(), std::uint64_t{0});
        }

        // Positive cross-DSO spill probes directly against libPhosphorMcpIpc.so
        // verify interposition triggers at the exact 32-to-33 tool and param bounds.
        {
            const McpIpcManifest spillTools = makeValidManifest(33, 3);
            bool ok = false;
            AllocSnapshot snap;
            {
                AllocScope scope;
                ok = spillTools.problem().isEmpty();
                snap = scope.snapshot();
            }
            QVERIFY(ok);
            QVERIFY2(snap.totalAllocs() > 0, "Expected heap spill in libPhosphorMcpIpc past 32 tools");
        }
        {
            const McpIpcManifest spillParams = makeValidManifest(1, 33);
            bool ok = false;
            AllocSnapshot snap;
            {
                AllocScope scope;
                ok = spillParams.problem().isEmpty();
                snap = scope.snapshot();
            }
            QVERIFY(ok);
            QVERIFY2(snap.totalAllocs() > 0, "Expected heap spill in libPhosphorMcpIpc past 32 params");
        }
#endif
    }
};

QTEST_GUILESS_MAIN(McpIpcDodTest)
#include "test_phosphor_mcp_ipc_dod.moc"
