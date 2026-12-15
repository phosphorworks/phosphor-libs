// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIdentity/ScreenId.h>
#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorIdentity/WindowId.h>

#include <QByteArray>
#include <QObject>
#include <QString>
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
#define PHOSPHOR_IDENTITY_ALLOC_INTERPOSE 1
#endif
#else
#define PHOSPHOR_IDENTITY_ALLOC_INTERPOSE 1
#endif
#endif

#if defined(PHOSPHOR_IDENTITY_ALLOC_INTERPOSE)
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

__attribute__((constructor(101))) void initAllocInterposer() noexcept
{
    resolveAllocators();
}

thread_local int t_trackDepth = 0;
thread_local std::size_t t_mallocAllocs = 0;
thread_local std::size_t t_newAllocs = 0;

void recordMalloc() noexcept
{
    if (t_trackDepth > 0) {
        ++t_mallocAllocs;
    }
}

void recordNew() noexcept
{
    if (t_trackDepth > 0) {
        ++t_newAllocs;
    }
}

void* checkedMalloc(size_t size, bool countAsNew) noexcept
{
    if (t_resolving) {
        return bootstrapAlloc(size);
    }
    resolveAllocators();
    if (countAsNew) {
        recordNew();
    } else {
        recordMalloc();
    }
    return g_realMalloc(size);
}

int checkedPosixMemalign(void** memptr, size_t alignment, size_t size, bool countAsNew) noexcept
{
    if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
        return EINVAL;
    }
    if (t_resolving) {
        void* p = bootstrapAlloc(size, alignment);
        if (!p) {
            return ENOMEM;
        }
        *memptr = p;
        return 0;
    }
    resolveAllocators();
    if (countAsNew) {
        recordNew();
    } else {
        recordMalloc();
    }
    return g_realPosixMemalign(memptr, alignment, size);
}

struct ScopedAllocCounter
{
    ScopedAllocCounter() noexcept
        : m_startMalloc(t_mallocAllocs)
        , m_startNew(t_newAllocs)
    {
        ++t_trackDepth;
    }
    ~ScopedAllocCounter() noexcept
    {
        --t_trackDepth;
    }
    ScopedAllocCounter(const ScopedAllocCounter&) = delete;
    ScopedAllocCounter& operator=(const ScopedAllocCounter&) = delete;

    std::size_t mallocAllocs() const noexcept
    {
        return t_mallocAllocs - m_startMalloc;
    }
    std::size_t newAllocs() const noexcept
    {
        return t_newAllocs - m_startNew;
    }
    std::size_t totalAllocs() const noexcept
    {
        return mallocAllocs() + newAllocs();
    }

private:
    std::size_t m_startMalloc;
    std::size_t m_startNew;
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(size_t size) noexcept
{
    return checkedMalloc(size, false);
}

__attribute__((visibility("default"))) void* calloc(size_t nmemb, size_t size) noexcept
{
    if (t_resolving) {
        if (nmemb != 0 && size > SIZE_MAX / nmemb) {
            return nullptr;
        }
        const size_t total = nmemb * size;
        void* p = bootstrapAlloc(total);
        if (p) {
            std::memset(p, 0, total);
        }
        return p;
    }
    resolveAllocators();
    recordMalloc();
    return g_realCalloc(nmemb, size);
}

__attribute__((visibility("default"))) void* realloc(void* ptr, size_t size) noexcept
{
    if (t_resolving) {
        if (size == 0) {
            return nullptr;
        }
        void* p = bootstrapAlloc(size);
        if (p && ptr && isBootstrapPtr(ptr)) {
            const auto src = reinterpret_cast<uintptr_t>(ptr);
            const auto dst = reinterpret_cast<uintptr_t>(p);
            const size_t avail = (dst > src) ? static_cast<size_t>(dst - src) : 0;
            const size_t copySize = (avail < size) ? avail : size;
            if (copySize > 0) {
                std::memmove(p, ptr, copySize);
            }
        }
        return p;
    }
    resolveAllocators();
    if (isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        recordMalloc();
        void* p = g_realMalloc(size);
        if (p) {
            const auto src = reinterpret_cast<uintptr_t>(ptr);
            const auto end = reinterpret_cast<uintptr_t>(g_bootstrapBuf + sizeof(g_bootstrapBuf));
            const size_t avail = static_cast<size_t>(end - src);
            std::memcpy(p, ptr, avail < size ? avail : size);
        }
        return p;
    }
    if (size > 0) {
        recordMalloc();
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (t_resolving) {
        return;
    }
    resolveAllocators();
    g_realFree(ptr);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, size_t alignment, size_t size) noexcept
{
    return checkedPosixMemalign(memptr, alignment, size, false);
}

__attribute__((visibility("default"))) void* aligned_alloc(size_t alignment, size_t size) noexcept
{
    if (t_resolving) {
        return bootstrapAlloc(size, alignment);
    }
    resolveAllocators();
    recordMalloc();
    return g_realAlignedAlloc(alignment, size);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (void* p = checkedMalloc(size == 0 ? 1 : size, true)) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size == 0 ? 1 : size, true);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size == 0 ? 1 : size, true);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    void* p = nullptr;
    const size_t a = static_cast<size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<size_t>(align);
    if (checkedPosixMemalign(&p, a, size == 0 ? 1 : size, true) == 0 && p) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    void* p = nullptr;
    const size_t a = static_cast<size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<size_t>(align);
    if (checkedPosixMemalign(&p, a, size == 0 ? 1 : size, true) == 0) {
        return p;
    }
    return nullptr;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t&) noexcept
{
    return ::operator new(size, align, std::nothrow);
}

__attribute__((visibility("default"))) void operator delete(void* p) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::size_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::size_t, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::size_t, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
    std::free(p);
}

#endif // PHOSPHOR_IDENTITY_ALLOC_INTERPOSE

using namespace PhosphorIdentity;

class TestPhosphorIdentityDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void windowIdEdgeCases()
    {
        const QString comp = WindowId::buildCompositeId(QStringLiteral("org.kde.konsole"), QStringLiteral("uuid-1"));
        QCOMPARE(comp, QStringLiteral("org.kde.konsole|uuid-1"));
        QCOMPARE(WindowId::buildCompositeId(QStringLiteral("org.kde.konsole"), QString()),
                 QStringLiteral("org.kde.konsole"));
        QCOMPARE(WindowId::extractAppIdView(comp), QStringView(QStringLiteral("org.kde.konsole")));
        QCOMPARE(WindowId::extractInstanceIdView(comp), QStringView(QStringLiteral("uuid-1")));
        QCOMPARE(WindowId::extractAppIdView(QString()), QStringView());
        QCOMPARE(WindowId::extractInstanceIdView(QString()), QStringView());
        QCOMPARE(WindowId::extractAppIdView(QStringLiteral("firefox")), QStringView(QStringLiteral("firefox")));
        QCOMPARE(WindowId::extractInstanceIdView(QStringLiteral("firefox")), QStringView(QStringLiteral("firefox")));
        QCOMPARE(WindowId::extractAppIdView(QStringLiteral("|uuid-1")), QStringView());
        QCOMPARE(WindowId::extractInstanceIdView(QStringLiteral("|uuid-1")), QStringView(QStringLiteral("uuid-1")));
        QCOMPARE(WindowId::extractAppIdView(QStringLiteral("app|")), QStringView(QStringLiteral("app")));
        QCOMPARE(WindowId::extractInstanceIdView(QStringLiteral("app|")), QStringView());
        QCOMPARE(WindowId::extractAppId(comp), QStringLiteral("org.kde.konsole"));
        QCOMPARE(WindowId::extractInstanceId(comp), QStringLiteral("uuid-1"));

        QVERIFY(WindowId::sameWindowInstance(QStringLiteral("a|uuid-1"), QStringLiteral("b|uuid-1")));
        QVERIFY(!WindowId::sameWindowInstance(QStringLiteral("a|uuid-1"), QStringLiteral("a|uuid-2")));
        QVERIFY(WindowId::sameWindowInstance(QStringLiteral("bare"), QStringLiteral("bare")));
        QVERIFY(!WindowId::sameWindowInstance(QStringLiteral("a|bare"), QStringLiteral("bare")));
        QVERIFY(!WindowId::sameWindowInstance(QStringLiteral("a|"), QStringLiteral("b|")));

        QCOMPARE(WindowId::normalizeAppId(QStringLiteral("org.kde.konsole"), QStringLiteral("Konsole")),
                 QStringLiteral("org.kde.konsole"));
        QCOMPARE(WindowId::normalizeAppId(QStringLiteral("  org.kde.konsole  "), QString()),
                 QStringLiteral("org.kde.konsole"));
        QCOMPARE(WindowId::normalizeAppId(QString(), QStringLiteral("resource myclass")), QStringLiteral("myclass"));
        QCOMPARE(WindowId::normalizeAppId(QStringLiteral("  Org.KDE.Konsole  "), QString()),
                 QStringLiteral("org.kde.konsole"));
        QCOMPARE(WindowId::normalizeAppId(QStringLiteral("   "), QStringLiteral("my resource SomeClass  ")),
                 QStringLiteral("someclass"));
        QCOMPARE(WindowId::normalizeAppId(QString(), QStringLiteral("   ")), QString());
        QCOMPARE(WindowId::normalizeAppId(QStringLiteral("Caf\u00c9"), QString()), QStringLiteral("caf\u00e9"));

        QVERIFY(WindowId::isValidAppId(QStringLiteral("org.kde.dolphin")));
        QVERIFY(!WindowId::isValidAppId(QString()));
        QVERIFY(!WindowId::isValidAppId(QStringLiteral("two words")));

        QCOMPARE(WindowId::deriveShortName(QStringLiteral("firefox")), QStringLiteral("firefox"));
        QCOMPARE(WindowId::deriveShortName(QStringLiteral("org.kde.dolphin")), QStringLiteral("dolphin"));
        QCOMPARE(WindowId::deriveShortName(QStringLiteral("org.kde.dolphin...")), QStringLiteral("dolphin"));
        QCOMPARE(WindowId::deriveShortName(QStringLiteral("...")), QString());

        QVERIFY(WindowId::appIdMatches(QStringLiteral("org.mozilla.firefox"), QStringLiteral("Firefox")));
        QVERIFY(WindowId::appIdMatches(QStringLiteral("org.kde.systemsettings5"), QStringLiteral("systemsettings")));
        QVERIFY(!WindowId::appIdMatches(QStringLiteral("org.mozilla.firefox"), QStringLiteral("fire")));
    }

    void virtualScreenIdEdgeCases()
    {
        const QString vs0 = VirtualScreenId::make(QStringLiteral("DEL:U2720Q:123"), 0);
        const QString vs2 = VirtualScreenId::make(QStringLiteral("DEL:U2720Q:123"), 2);
        QCOMPARE(vs0, QStringLiteral("DEL:U2720Q:123/vs:0"));
        QCOMPARE(VirtualScreenId::make(QString(), 0), QString());
        QCOMPARE(VirtualScreenId::make(QStringLiteral("DEL:U2720Q:123"), -1), QString());

        QVERIFY(VirtualScreenId::isVirtual(vs0));
        QVERIFY(!VirtualScreenId::isVirtual(QStringLiteral("/vs:0")));
        QVERIFY(!VirtualScreenId::isVirtual(QStringLiteral("DEL:U2720Q:123")));

        QCOMPARE(VirtualScreenId::extractPhysicalIdView(vs0), QStringView(QStringLiteral("DEL:U2720Q:123")));
        QCOMPARE(VirtualScreenId::extractPhysicalIdView(QStringLiteral("DEL:U2720Q:123")),
                 QStringView(QStringLiteral("DEL:U2720Q:123")));
        QCOMPARE(VirtualScreenId::extractPhysicalIdView(QStringLiteral("/vs:0")), QStringView(QStringLiteral("/vs:0")));
        QCOMPARE(VirtualScreenId::extractPhysicalId(vs0), QStringLiteral("DEL:U2720Q:123"));
        QCOMPARE(VirtualScreenId::extractIndex(vs0), 0);
        QCOMPARE(VirtualScreenId::extractIndex(vs2), 2);
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("DEL/vs:2147483647")), std::numeric_limits<int>::max());
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("DEL/vs:2147483648")), -1);
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("DEL/vs:")), -1);
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("DEL/vs: 3")), 3);
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("DEL/vs:-1")), -1);
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("DEL/vs:abc")), -1);
        QCOMPARE(VirtualScreenId::extractIndex(QStringLiteral("/vs:0")), -1);

        QVERIFY(VirtualScreenId::samePhysical(vs0, vs2));
        QVERIFY(VirtualScreenId::samePhysical(vs0, QStringLiteral("DEL:U2720Q:123")));
        QVERIFY(!VirtualScreenId::samePhysical(vs0, QStringLiteral("LG:27GP950:999/vs:0")));

        QVERIFY(VirtualScreenId::isVirtualScreenCrossing(vs0, vs2));
        QVERIFY(VirtualScreenId::isVirtualScreenCrossing(vs0, QStringLiteral("DEL:U2720Q:123")));
        QVERIFY(!VirtualScreenId::isVirtualScreenCrossing(vs0, vs0));
        QVERIFY(!VirtualScreenId::isVirtualScreenCrossing(QStringLiteral("DEL:1"), QStringLiteral("LG:2")));
        QVERIFY(!VirtualScreenId::isVirtualScreenCrossing(vs0, QStringLiteral("LG:27GP950:999/vs:0")));

        QCOMPARE(VirtualScreenId::onOutput(vs2, QStringLiteral("LG:27GP950:999")),
                 QStringLiteral("LG:27GP950:999/vs:2"));
        QCOMPARE(VirtualScreenId::onOutput(QStringLiteral("DEL:U2720Q:123"), QStringLiteral("LG:27GP950:999")),
                 QStringLiteral("LG:27GP950:999"));
    }

    void screenIdEdgeCases()
    {
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0x0001C1A3")), QStringLiteral("115107"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0XFFFFFFFF")), QStringLiteral("4294967295"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0x00000000001")), QStringLiteral("1"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0x100000000")), QStringLiteral("0x100000000"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0x0000")), QStringLiteral("0x0000"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0x")), QStringLiteral("0x"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("0x10 ")), QStringLiteral("16"));
        QCOMPARE(ScreenId::normalizeHexSerial(QStringLiteral("12345")), QStringLiteral("12345"));

        QCOMPARE(ScreenId::buildBaseId(QStringLiteral("DEL"), QStringLiteral("U2720Q"), QStringLiteral("115107")),
                 QStringLiteral("DEL:U2720Q:115107"));
        QCOMPARE(ScreenId::buildBaseId(QStringLiteral("DEL"), QStringLiteral("U2720Q"), QString()),
                 QStringLiteral("DEL:U2720Q"));
        QCOMPARE(ScreenId::buildBaseId(QString(), QStringLiteral("U2720Q"), QString()), QStringLiteral(":U2720Q"));
        QCOMPARE(ScreenId::buildBaseId(QString(), QString(), QString()), QString());
    }

    void hotPathsZeroHeapAllocations()
    {
#if defined(PHOSPHOR_IDENTITY_ALLOC_INTERPOSE)
        // Positive control 1: cross-DSO C malloc inside libQt6Core.so.
        {
            QByteArray probe;
            std::size_t mallocCount = 0;
            {
                ScopedAllocCounter counter;
                probe = QByteArray(128, 'p');
                mallocCount = counter.mallocAllocs();
            }
            QCOMPARE(probe.size(), qsizetype{128});
            QVERIFY2(mallocCount > 0, "Expected cross-DSO C malloc inside libQt6Core.so to be observed");
        }

        // Positive control 2: cross-DSO operator new inside libQt6Core.so (QObjectPrivate).
        {
            std::size_t newCount = 0;
            {
                ScopedAllocCounter counter;
                QObject obj;
                newCount = counter.newAllocs();
                Q_UNUSED(obj);
            }
            QVERIFY2(newCount > 0, "Expected cross-DSO operator new inside libQt6Core.so to be observed");
        }

        const QString winA = QStringLiteral("org.kde.konsole|{11111111-2222-3333-4444-555555555555}");
        const QString winB = QStringLiteral("konsole|{11111111-2222-3333-4444-555555555555}");
        const QString desktopLower = QStringLiteral("org.kde.konsole");
        const QString bareClass = QStringLiteral("alacritty");
        const QString emptyStr;
        const QString vsA = QStringLiteral("DEL:U2720Q:123456/vs:0");
        const QString vsB = QStringLiteral("DEL:U2720Q:123456/vs:1");
        const QString decSerial = QStringLiteral("115107");
        const QString pattern = QStringLiteral("konsole");

        std::size_t totalAllocs = 0;
        bool allOk = true;
        {
            ScopedAllocCounter counter;
            for (int iter = 0; iter < 32; ++iter) {
                allOk = allOk && (WindowId::extractAppIdView(winA).size() == 15);
                allOk = allOk && (WindowId::extractInstanceIdView(winA).size() == 38);
                allOk = allOk && WindowId::sameWindowInstance(winA, winB);
                allOk = allOk && (WindowId::normalizeAppId(desktopLower, bareClass).size() == desktopLower.size());
                allOk = allOk && (WindowId::normalizeAppId(emptyStr, bareClass).size() == bareClass.size());
                allOk = allOk && (WindowId::deriveShortName(bareClass).size() == bareClass.size());
                allOk = allOk && WindowId::isValidAppId(desktopLower);
                allOk = allOk && WindowId::appIdMatches(desktopLower, pattern);

                allOk = allOk && VirtualScreenId::isVirtual(vsA);
                allOk = allOk && (VirtualScreenId::extractPhysicalIdView(vsA).size() == 17);
                allOk = allOk && (VirtualScreenId::extractIndex(vsA) == 0);
                allOk = allOk && VirtualScreenId::samePhysical(vsA, vsB);
                allOk = allOk && VirtualScreenId::isVirtualScreenCrossing(vsA, vsB);

                allOk = allOk && (ScreenId::normalizeHexSerial(decSerial).size() == decSerial.size());
            }
            totalAllocs = counter.totalAllocs();
        }
        QVERIFY(allOk);
        QCOMPARE(totalAllocs, std::size_t{0});

        // Single-allocation budget checks for constructing/formatting paths:
        // 5 single-allocation calls per iteration across 32 iterations == 160 allocations total.
        const QString phys = QStringLiteral("DEL:U2720Q:123456");
        const QString hexSerial = QStringLiteral("0x0001C1A3");
        const QString manuf = QStringLiteral("DEL");
        const QString model = QStringLiteral("U2720Q");
        const QString upperDesktop = QStringLiteral("  Org.KDE.Konsole  ");
        std::size_t singleAllocTotal = 0;
        bool singleAllocOk = true;
        {
            ScopedAllocCounter counter;
            for (int iter = 0; iter < 32; ++iter) {
                const QString made = VirtualScreenId::make(phys, iter);
                const QString normHex = ScreenId::normalizeHexSerial(hexSerial);
                const QString base3 = ScreenId::buildBaseId(manuf, model, decSerial);
                const QString base2 = ScreenId::buildBaseId(manuf, model, emptyStr);
                const QString normUpper = WindowId::normalizeAppId(upperDesktop, emptyStr);
                singleAllocOk = singleAllocOk && !made.isEmpty() && (normHex == decSerial) && (base3.size() == 17)
                    && (base2.size() == 10) && (normUpper.size() == 15);
            }
            singleAllocTotal = counter.totalAllocs();
        }
        QVERIFY(singleAllocOk);
        QCOMPARE(singleAllocTotal, std::size_t{160});
#else
        QSKIP("Allocator interposition is disabled under sanitizers or non-Linux targets");
#endif
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIdentityDod)

#include "test_identity_dod.moc"
