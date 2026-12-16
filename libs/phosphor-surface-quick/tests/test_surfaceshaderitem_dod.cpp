// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurfaceQuick/SurfaceShaderItem.h>

#include <PhosphorSurface/SurfacePackLocation.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPointF>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QRectF>
#include <QSGNode>
#include <QScopeGuard>
#include <QSizeF>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

using PhosphorSurfaceQuick::SurfaceShaderItem;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (C malloc family + C++ operator new/new[])
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_LEAK__)                        \
    || defined(__SANITIZE_UNDEFINED__)
#define SURFACE_QUICK_DOD_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define SURFACE_QUICK_DOD_HAS_SANITIZER 1
#else
#define SURFACE_QUICK_DOD_HAS_SANITIZER 0
#endif
#else
#define SURFACE_QUICK_DOD_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !SURFACE_QUICK_DOD_HAS_SANITIZER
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

    AllocScope() noexcept
        : m_prevCounting(t_countAllocs)
        , m_prevNew(t_newCount)
        , m_prevMalloc(t_mallocCount)
        , m_prevBytes(t_allocBytes)
    {
        t_newCount = 0;
        t_mallocCount = 0;
        t_allocBytes = 0;
        t_countAllocs = true;
    }

    ~AllocScope() noexcept
    {
        if (!m_finished) {
            finish();
        }
    }

    AllocScope(const AllocScope&) = delete;
    AllocScope& operator=(const AllocScope&) = delete;
    AllocScope(AllocScope&&) = delete;
    AllocScope& operator=(AllocScope&&) = delete;

    void finish() noexcept
    {
        if (m_finished) {
            return;
        }
        m_finished = true;
        newCount = t_newCount;
        mallocCount = t_mallocCount;
        totalCount = newCount + mallocCount;
        bytes = t_allocBytes;
        t_countAllocs = m_prevCounting;
        t_newCount = m_prevNew + (m_prevCounting ? newCount : 0);
        t_mallocCount = m_prevMalloc + (m_prevCounting ? mallocCount : 0);
        t_allocBytes = m_prevBytes + (m_prevCounting ? bytes : 0);
    }

private:
    bool m_prevCounting = false;
    bool m_finished = false;
    uint64_t m_prevNew = 0;
    uint64_t m_prevMalloc = 0;
    uint64_t m_prevBytes = 0;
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
        g_realReallocArray = reinterpret_cast<ReallocArrayFn>(dlsym(RTLD_NEXT, "reallocarray"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        g_realMemalign = reinterpret_cast<MemalignFn>(dlsym(RTLD_NEXT, "memalign"));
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
            void* p = bootstrapAlloc(size);
            if (p && ptr && isBootstrapPtr(ptr) && size > 0) {
                const auto* src = reinterpret_cast<const unsigned char*>(ptr);
                const auto* dst = reinterpret_cast<const unsigned char*>(p);
                const std::size_t avail = dst > src ? static_cast<std::size_t>(dst - src) : 0;
                const std::size_t toCopy = size < avail ? size : avail;
                if (toCopy > 0) {
                    std::memmove(p, ptr, toCopy);
                }
            }
            return p;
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
        void* p = g_realMalloc(size);
        if (p) {
            const auto off = static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(ptr) - g_bootstrapBuf);
            const std::size_t avail = sizeof(g_bootstrapBuf) - off;
            std::memcpy(p, ptr, size < avail ? size : avail);
        }
        return p;
    }
    if (t_countAllocs && size > 0) {
        ++t_mallocCount;
        t_allocBytes += size;
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void* reallocarray(void* ptr, std::size_t nmemb, std::size_t size) noexcept
{
    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        errno = ENOMEM;
        return nullptr;
    }
    const std::size_t total = nmemb * size;
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return realloc(ptr, total);
        }
        ensureRealAllocators();
    }
    if (isBootstrapPtr(ptr) || !g_realReallocArray) {
        return realloc(ptr, total);
    }
    if (t_countAllocs && total > 0) {
        ++t_mallocCount;
        t_allocBytes += total;
    }
    return g_realReallocArray(ptr, nmemb, size);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, std::size_t alignment,
                                                          std::size_t size) noexcept
{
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
    if (t_countAllocs) {
        ++t_mallocCount;
        t_allocBytes += size;
    }
    if (g_realPosixMemalign) {
        return g_realPosixMemalign(memptr, alignment, size);
    }
    return ENOMEM;
}

__attribute__((visibility("default"))) void* aligned_alloc(std::size_t alignment, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
        t_allocBytes += size;
    }
    if (g_realAlignedAlloc) {
        return g_realAlignedAlloc(alignment, size);
    }
    return nullptr;
}

__attribute__((visibility("default"))) void* memalign(std::size_t alignment, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
        t_allocBytes += size;
    }
    if (g_realMemalign) {
        return g_realMemalign(alignment, size);
    }
    return nullptr;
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

namespace {

void* allocNewImpl(std::size_t size, std::size_t alignment, bool nothrow)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    const std::size_t req = size == 0 ? 1 : size;
    if (t_countAllocs) {
        ++t_newCount;
        t_allocBytes += req;
    }
    void* ptr = nullptr;
    if (alignment > alignof(std::max_align_t)) {
        if (g_realPosixMemalign) {
            const std::size_t effAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
            if (g_realPosixMemalign(&ptr, effAlign, req) != 0) {
                ptr = nullptr;
            }
        }
    } else {
        ptr = g_realMalloc(req);
    }
    if (!ptr && !nothrow) {
        std::abort();
    }
    return ptr;
}

} // namespace

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    return allocNewImpl(size, alignof(std::max_align_t), false);
}
__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return allocNewImpl(size, alignof(std::max_align_t), false);
}
__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return allocNewImpl(size, alignof(std::max_align_t), true);
}
__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return allocNewImpl(size, alignof(std::max_align_t), true);
}
__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t al)
{
    return allocNewImpl(size, static_cast<std::size_t>(al), false);
}
__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t al)
{
    return allocNewImpl(size, static_cast<std::size_t>(al), false);
}
__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t al,
                                                          const std::nothrow_t&) noexcept
{
    return allocNewImpl(size, static_cast<std::size_t>(al), true);
}
__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t al,
                                                            const std::nothrow_t&) noexcept
{
    return allocNewImpl(size, static_cast<std::size_t>(al), true);
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}
__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}
#endif

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

class SurfaceShaderItemProbe : public SurfaceShaderItem
{
public:
    using SurfaceShaderItem::SurfaceShaderItem;

    QSGNode* driveUpdatePaintNode(QSGNode* oldNode)
    {
        return updatePaintNode(oldNode, nullptr);
    }
};

namespace {

bool writeTextFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return file.write(content) == content.size();
}

const QByteArray kMinimalVert = QByteArrayLiteral(
    "#version 450\n"
    "layout(location = 0) in vec4 qt_Vertex;\n"
    "layout(location = 1) in vec2 qt_MultiTexCoord0;\n"
    "layout(location = 0) out vec2 vTexCoord;\n"
    "void main() {\n"
    "    vTexCoord = qt_MultiTexCoord0;\n"
    "    gl_Position = qt_Vertex;\n"
    "}\n");

const QByteArray kMinimalFrag = QByteArrayLiteral(
    "#version 450\n"
    "layout(location = 0) in vec2 vTexCoord;\n"
    "layout(location = 0) out vec4 fragColor;\n"
    "void main() {\n"
    "    fragColor = vec4(vTexCoord, 0.0, 1.0);\n"
    "}\n");

} // namespace

class SurfaceShaderItemDodTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void crossDsoAllocationProbeDetectsLibraryAllocs()
    {
#if SURFACE_QUICK_DOD_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
        const QString packDir = tempDir.filePath(QStringLiteral("probe"));
        QVERIFY(QDir().mkpath(sharedDir));
        QVERIFY(QDir().mkpath(packDir));
        QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
        QVERIFY(writeTextFile(packDir + QStringLiteral("/effect.frag"), kMinimalFrag));

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(320.0, 200.0));
        item.setShaderIncludePaths({sharedDir, tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(packDir + QStringLiteral("/effect.frag")));

        uint64_t newAllocs = 0;
        uint64_t mallocAllocs = 0;
        QSGNode* node = nullptr;
        {
            // Direct cross-DSO call into libPhosphorSurfaceQuick.so: first
            // updatePaintNode creates ShaderNodeRhi via operator new and loads
            // shader sources through Qt containers (malloc).
            AllocScope scope;
            node = item.driveUpdatePaintNode(nullptr);
            scope.finish();
            newAllocs = scope.newCount;
            mallocAllocs = scope.mallocCount;
        }
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QVERIFY2(newAllocs > 0, "Interposer did not observe operator new inside libPhosphorSurfaceQuick.so");
        QVERIFY2(mallocAllocs > 0, "Interposer did not observe malloc inside libPhosphorSurfaceQuick.so");
#endif
    }

    void steadyStateUpdatePaintNodeZeroAllocNoBackdrop()
    {
#if SURFACE_QUICK_DOD_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
        const QString packDir = tempDir.filePath(QStringLiteral("glow"));
        QVERIFY(QDir().mkpath(sharedDir));
        QVERIFY(QDir().mkpath(packDir));
        QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
        QVERIFY(writeTextFile(packDir + QStringLiteral("/effect.frag"), kMinimalFrag));

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(400.0, 300.0));
        item.setSurfaceScale(2.0);
        item.setSurfaceFocused(true);
        item.setSurfaceSize(QSizeF(800.0, 600.0));
        item.setSurfaceFrameTopLeft(QPointF(8.0, 8.0));
        item.setSurfaceFrameSize(QSizeF(784.0, 584.0));
        item.setShaderIncludePaths({sharedDir, tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(packDir + QStringLiteral("/effect.frag")));

        QSGNode* node = item.driveUpdatePaintNode(nullptr);
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);
        // Warm one reuse frame so any one-time node setup settles.
        node = item.driveUpdatePaintNode(node);

        uint64_t totalAllocs = 0;
        bool allValid = true;
        {
            AllocScope scope;
            for (int i = 0; i < 1000; ++i) {
                node = item.driveUpdatePaintNode(node);
                allValid = allValid && (node != nullptr);
            }
            scope.finish();
            totalAllocs = scope.totalCount;
        }
        QVERIFY(allValid);
        QCOMPARE(totalAllocs, uint64_t(0));
#endif
    }

    void steadyStateUpdatePaintNodeZeroAllocWithBackdrop()
    {
#if SURFACE_QUICK_DOD_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
        const QString packDir = tempDir.filePath(QStringLiteral("blur"));
        QVERIFY(QDir().mkpath(sharedDir));
        QVERIFY(QDir().mkpath(packDir));
        QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
        QVERIFY(writeTextFile(packDir + QStringLiteral("/effect.frag"), kMinimalFrag));

        QImage wallpaper(1920, 1080, QImage::Format_RGBA8888);
        wallpaper.fill(Qt::darkBlue);

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(400.0, 300.0));
        item.setUseWallpaper(true);
        item.setWallpaperTexture(wallpaper);
        item.setBackdropScreenRect(QRectF(0.0, 0.0, 1920.0, 1080.0));
        item.setBackdropSurfaceRect(QRectF(100.0, 50.0, 400.0, 300.0));
        item.setShaderIncludePaths({sharedDir, tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(packDir + QStringLiteral("/effect.frag")));

        QSGNode* node = item.driveUpdatePaintNode(nullptr);
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);
        node = item.driveUpdatePaintNode(node);

        uint64_t totalAllocs = 0;
        bool allValid = true;
        {
            AllocScope scope;
            for (int i = 0; i < 1000; ++i) {
                node = item.driveUpdatePaintNode(node);
                allValid = allValid && (node != nullptr);
            }
            scope.finish();
            totalAllocs = scope.totalCount;
        }
        QVERIFY(allValid);
        QCOMPARE(totalAllocs, uint64_t(0));
#endif
    }

    void steadyStateUpdatePaintNodeZeroAllocInErrorStatus()
    {
#if SURFACE_QUICK_DOD_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString packDir = tempDir.filePath(QStringLiteral("broken"));
        QVERIFY(QDir().mkpath(packDir));
        const QString fragPath = packDir + QStringLiteral("/effect.frag");
        QVERIFY(writeTextFile(fragPath, kMinimalFrag));

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(200.0, 100.0));
        // No surface.vert anywhere -> transitions to Status::Error.
        item.setShaderIncludePaths({tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(fragPath));

        QSGNode* node = item.driveUpdatePaintNode(nullptr);
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QCOMPARE(item.status(), SurfaceShaderItem::Status::Error);
        node = item.driveUpdatePaintNode(node);

        uint64_t totalAllocs = 0;
        bool stayedError = true;
        {
            AllocScope scope;
            for (int i = 0; i < 500; ++i) {
                node = item.driveUpdatePaintNode(node);
                stayedError = stayedError && (node != nullptr) && (item.status() == SurfaceShaderItem::Status::Error);
            }
            scope.finish();
            totalAllocs = scope.totalCount;
        }
        QVERIFY(stayedError);
        QCOMPARE(totalAllocs, uint64_t(0));
#endif
    }

    void surfaceStateGettersAndSettersZeroAlloc()
    {
#if SURFACE_QUICK_DOD_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        SurfaceShaderItem item;
        const QSizeF sizeA(800.0, 600.0);
        const QSizeF sizeB(1024.0, 768.0);
        const QPointF tlA(8.0, 8.0);
        const QPointF tlB(16.0, 16.0);
        const QRectF screenA(0.0, 0.0, 1920.0, 1080.0);
        const QRectF surfA(100.0, 50.0, 400.0, 300.0);
        const QRectF surfB(120.0, 60.0, 420.0, 320.0);

        // Warm once before measuring so QQuickItem internal state is initialized.
        item.setSurfaceOpacity(0.8);
        item.setSurfaceScale(2.0);
        item.setSurfaceFocused(true);
        item.setSurfaceSize(sizeA);
        item.setSurfaceFrameTopLeft(tlA);
        item.setSurfaceFrameSize(sizeA);
        item.setBackdropScreenRect(screenA);
        item.setBackdropSurfaceRect(surfA);

        uint64_t totalAllocs = 0;
        qreal opacityAcc = 0.0;
        {
            AllocScope scope;
            for (int i = 0; i < 1000; ++i) {
                const bool odd = (i & 1) != 0;
                item.setSurfaceOpacity(odd ? 0.5 : 1.0);
                item.setSurfaceScale(odd ? 1.5 : 2.0);
                item.setSurfaceFocused(odd);
                item.setSurfaceSize(odd ? sizeA : sizeB);
                item.setSurfaceFrameTopLeft(odd ? tlA : tlB);
                item.setSurfaceFrameSize(odd ? sizeA : sizeB);
                item.setBackdropScreenRect(screenA);
                item.setBackdropSurfaceRect(odd ? surfA : surfB);
                // Idempotent repeats.
                item.setSurfaceOpacity(odd ? 0.5 : 1.0);
                item.setSurfaceFocused(odd);
                item.setBackdropScreenRect(screenA);
                opacityAcc += item.surfaceOpacity() + item.surfaceScale();
            }
            scope.finish();
            totalAllocs = scope.totalCount;
        }
        QVERIFY(opacityAcc > 0.0);
        QCOMPARE(totalAllocs, uint64_t(0));
#endif
    }

    void packSiblingSharedResolutionHandlesCleanNonAsciiDotSegmentsAndLongPaths()
    {
        // Clean ASCII pack outside XDG roots: sibling shared/ must be found and
        // its surface.vert loaded even when shaderIncludePaths() is empty.
        {
            QTemporaryDir tempDir;
            QVERIFY(tempDir.isValid());
            const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
            const QString packDir = tempDir.filePath(QStringLiteral("vendored"));
            QVERIFY(QDir().mkpath(sharedDir));
            QVERIFY(QDir().mkpath(packDir));
            QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
            const QString fragPath = packDir + QStringLiteral("/effect.frag");
            QVERIFY(writeTextFile(fragPath, kMinimalFrag));

            SurfaceShaderItemProbe item;
            item.setSize(QSizeF(200.0, 100.0));
            item.setShaderIncludePaths({});
            item.setShaderSource(QUrl::fromLocalFile(fragPath));

            QSGNode* node = item.driveUpdatePaintNode(nullptr);
            auto cleanup = qScopeGuard([&]() {
                if (node != nullptr) {
                    item.setSize(QSizeF(0.0, 0.0));
                    node = item.driveUpdatePaintNode(node);
                }
            });
            QVERIFY(node != nullptr);
            QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);
        }

        // Non-ASCII UTF-8 directory exercises the heap-encoded path fallback.
        {
            QTemporaryDir tempDir;
            QVERIFY(tempDir.isValid());
            const QString utf8Root = tempDir.filePath(QStringLiteral("caf\u00e9-packs"));
            const QString sharedDir = utf8Root + QStringLiteral("/shared");
            const QString packDir = utf8Root + QStringLiteral("/glow");
            QVERIFY(QDir().mkpath(sharedDir));
            QVERIFY(QDir().mkpath(packDir));
            QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
            const QString fragPath = packDir + QStringLiteral("/effect.frag");
            QVERIFY(writeTextFile(fragPath, kMinimalFrag));

            SurfaceShaderItemProbe item;
            item.setSize(QSizeF(200.0, 100.0));
            item.setShaderIncludePaths({});
            item.setShaderSource(QUrl::fromLocalFile(fragPath));

            QSGNode* node = item.driveUpdatePaintNode(nullptr);
            auto cleanup = qScopeGuard([&]() {
                if (node != nullptr) {
                    item.setSize(QSizeF(0.0, 0.0));
                    node = item.driveUpdatePaintNode(node);
                }
            });
            QVERIFY(node != nullptr);
            QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);
        }

        // Dot-segment path exercises the QFileInfo fallback for packDir.
        {
            QTemporaryDir tempDir;
            QVERIFY(tempDir.isValid());
            const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
            const QString packDir = tempDir.filePath(QStringLiteral("glow"));
            QVERIFY(QDir().mkpath(sharedDir));
            QVERIFY(QDir().mkpath(packDir));
            QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
            QVERIFY(writeTextFile(packDir + QStringLiteral("/effect.frag"), kMinimalFrag));
            const QString dotSegFrag = tempDir.path() + QStringLiteral("/shared/../glow/effect.frag");

            SurfaceShaderItemProbe item;
            item.setSize(QSizeF(200.0, 100.0));
            item.setShaderIncludePaths({});
            item.setShaderSource(QUrl::fromLocalFile(dotSegFrag));

            QSGNode* node = item.driveUpdatePaintNode(nullptr);
            auto cleanup = qScopeGuard([&]() {
                if (node != nullptr) {
                    item.setSize(QSizeF(0.0, 0.0));
                    node = item.driveUpdatePaintNode(node);
                }
            });
            QVERIFY(node != nullptr);
            QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);
        }

        // Path exceeding the 512-byte stack buffer exercises the heap spill.
        {
            QTemporaryDir tempDir;
            QVERIFY(tempDir.isValid());
            QString deepRoot = tempDir.path();
            const QString seg = QStringLiteral("/long_segment_0123456789abcdef0123456789abcdef");
            while (deepRoot.size() < 520) {
                deepRoot += seg;
            }
            const QString sharedDir = deepRoot + QStringLiteral("/shared");
            const QString packDir = deepRoot + QStringLiteral("/pack");
            QVERIFY(QDir().mkpath(sharedDir));
            QVERIFY(QDir().mkpath(packDir));
            QVERIFY(writeTextFile(sharedDir + QStringLiteral("/surface.vert"), kMinimalVert));
            const QString fragPath = packDir + QStringLiteral("/effect.frag");
            QVERIFY(writeTextFile(fragPath, kMinimalFrag));

            SurfaceShaderItemProbe item;
            item.setSize(QSizeF(200.0, 100.0));
            item.setShaderIncludePaths({});
            item.setShaderSource(QUrl::fromLocalFile(fragPath));

            QSGNode* node = item.driveUpdatePaintNode(nullptr);
            auto cleanup = qScopeGuard([&]() {
                if (node != nullptr) {
                    item.setSize(QSizeF(0.0, 0.0));
                    node = item.driveUpdatePaintNode(node);
                }
            });
            QVERIFY(node != nullptr);
            QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);
        }
    }

    void surfaceIncludePathsSkipsRegularFileNamedShared()
    {
        const QString subdir = QStringLiteral("phosphor-dod-test/surface");
        const QString root =
            QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QLatin1Char('/') + subdir;
        QVERIFY(QDir().mkpath(root));
        const QString fakeSharedFile = root + QStringLiteral("/shared");
        QVERIFY(writeTextFile(fakeSharedFile, QByteArrayLiteral("not a directory")));

        PhosphorSurfaceShaders::setSurfacePackDataSubdir(subdir);
        auto cleanup = qScopeGuard([&]() {
            PhosphorSurfaceShaders::setSurfacePackDataSubdir(QString());
            QDir(QFileInfo(root).absolutePath()).removeRecursively();
        });

        const QStringList paths = SurfaceShaderItem::surfaceIncludePaths();
        QVERIFY(!paths.contains(fakeSharedFile));
        QVERIFY(paths.contains(root));
    }

    void iterativeAnchorSearchPreservesPreOrderDfs()
    {
        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(QByteArrayLiteral("import QtQuick\nimport org.phosphor.surface\n"
                                       "Item {\n"
                                       "    width: 300; height: 200\n"
                                       "    property alias deco: deco\n"
                                       "    property alias firstDeep: firstDeep\n"
                                       "    property alias rootAnchor: rootAnchor\n"
                                       "    property alias untaggedTree: untaggedTree\n"
                                       "    Item {\n"
                                       "        id: preOrderTree\n"
                                       "        Item {\n"
                                       "            Item {\n"
                                       "                Item {\n"
                                       "                    id: firstDeep\n"
                                       "                    objectName: \"shaderAnchor\"\n"
                                       "                    width: 80; height: 40\n"
                                       "                }\n"
                                       "                Item {\n"
                                       "                    id: secondSameBranch\n"
                                       "                    property bool shaderAnchor: true\n"
                                       "                    width: 85; height: 45\n"
                                       "                }\n"
                                       "            }\n"
                                       "        }\n"
                                       "        Item {\n"
                                       "            id: secondShallow\n"
                                       "            property bool shaderAnchor: true\n"
                                       "            width: 90; height: 50\n"
                                       "        }\n"
                                       "    }\n"
                                       "    Item {\n"
                                       "        id: rootAnchor\n"
                                       "        property bool shaderAnchor: true\n"
                                       "        width: 100; height: 60\n"
                                       "        Item { property bool shaderAnchor: true }\n"
                                       "    }\n"
                                       "    Item {\n"
                                       "        id: untaggedTree\n"
                                       "        Item { Item {} Item {} }\n"
                                       "        Item {}\n"
                                       "    }\n"
                                       "    SurfaceDecoration {\n"
                                       "        id: deco\n"
                                       "        anchors.fill: parent\n"
                                       "        decorationChain: []\n"
                                       "        contentItem: preOrderTree\n"
                                       "    }\n"
                                       "}\n"),
                     QUrl(QStringLiteral("inline://SurfaceDecorationPreOrder.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(comp.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> root(comp.create());
        QVERIFY(root != nullptr);

        auto* deco = root->property("deco").value<QQuickItem*>();
        auto* firstDeep = root->property("firstDeep").value<QQuickItem*>();
        auto* rootAnchor = root->property("rootAnchor").value<QQuickItem*>();
        auto* untaggedTree = root->property("untaggedTree").value<QQuickItem*>();
        QVERIFY(deco != nullptr);
        QVERIFY(firstDeep != nullptr);
        QVERIFY(rootAnchor != nullptr);
        QVERIFY(untaggedTree != nullptr);

        // Pre-order DFS picks the first child in a multi-child subtree before
        // later siblings in both inner and outer branches.
        QCOMPARE(deco->property("shaderAnchorItem").value<QQuickItem*>(), firstDeep);

        // When contentItem itself is tagged, it wins immediately over children.
        deco->setProperty("contentItem", QVariant::fromValue(rootAnchor));
        QCOMPARE(deco->property("shaderAnchorItem").value<QQuickItem*>(), rootAnchor);

        // A tree with no tagged item exhausts the stack and resolves to null.
        deco->setProperty("contentItem", QVariant::fromValue(untaggedTree));
        QCOMPARE(deco->property("shaderAnchorItem").value<QQuickItem*>(), nullptr);
    }
};

QTEST_MAIN(SurfaceShaderItemDodTest)
#include "test_surfaceshaderitem_dod.moc"
