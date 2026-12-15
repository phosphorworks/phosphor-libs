// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorScripting/LuauEngine.h>
#include <PhosphorScripting/LuauWatchdog.h>

#include <QTest>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <thread>

using namespace std::chrono_literals;
using PhosphorScripting::LuauEngine;
using PhosphorScripting::LuauWatchdog;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_SCRIPTING_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_SCRIPTING_HAS_SANITIZER 1
#else
#define PHOSPHOR_SCRIPTING_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_SCRIPTING_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHOR_SCRIPTING_HAS_SANITIZER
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

#endif // !defined(Q_MOC_RUN) && !PHOSPHOR_SCRIPTING_HAS_SANITIZER

class TestScriptingDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void watchdogEarlierDeadlineWakesPromptly()
    {
        LuauWatchdog wd;
        int keyLong = 0;
        int keyShort = 0;
        auto flagLong = std::make_shared<std::atomic<bool>>(false);
        auto flagShort = std::make_shared<std::atomic<bool>>(false);
        wd.registerFlag(&keyLong, flagLong);
        wd.registerFlag(&keyShort, flagShort);

        // Arm a long deadline first so the supervisor thread sleeps in wait_until.
        wd.arm(&keyLong, 5000);
        std::this_thread::sleep_for(15ms);

        // Arm a much shorter deadline on a second key. The supervisor must wake
        // early instead of sleeping through the 5000 ms wait.
        const auto start = std::chrono::steady_clock::now();
        wd.arm(&keyShort, 30);
        QTRY_VERIFY_WITH_TIMEOUT(flagShort->load(std::memory_order_relaxed), 1500);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        QVERIFY2(elapsed < 2000ms, "Earlier deadline did not wake supervisor promptly");
        QVERIFY(!flagLong->load(std::memory_order_relaxed));

        wd.disarm(&keyLong);
        wd.unregister(&keyLong);
        wd.unregister(&keyShort);
    }

    void watchdogKeyReuseDoesNotFireStaleDeadline()
    {
        LuauWatchdog wd;
        int key = 0;
        auto flag1 = std::make_shared<std::atomic<bool>>(false);
        wd.registerFlag(&key, flag1);
        wd.arm(&key, 30);
        // Give the supervisor thread time to enter wait_until for (&key, gen).
        std::this_thread::sleep_for(5ms);

        // Unregister and immediately reuse the same key address with a 5000 ms
        // deadline. Global monotonic generations prevent ABA from firing flag2 early.
        wd.disarm(&key);
        wd.unregister(&key);
        auto flag2 = std::make_shared<std::atomic<bool>>(false);
        wd.registerFlag(&key, flag2);
        wd.arm(&key, 5000);

        std::this_thread::sleep_for(80ms);
        QVERIFY(!flag1->load(std::memory_order_relaxed));
        QVERIFY(!flag2->load(std::memory_order_relaxed));

        wd.disarm(&key);
        wd.unregister(&key);
    }

    void watchdogSwapAndPopAndReregister()
    {
        LuauWatchdog wd;
        std::array<int, 8> keys{};
        std::array<std::shared_ptr<std::atomic<bool>>, 8> flags;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            flags[i] = std::make_shared<std::atomic<bool>>(false);
            wd.registerFlag(&keys[i], flags[i]);
        }

        // Re-register an armed key with a fresh flag. Its original 20 ms deadline
        // is shorter than keys[7]'s 60 ms deadline below so neither flag may fire.
        wd.arm(&keys[2], 20);
        auto replacement = std::make_shared<std::atomic<bool>>(false);
        wd.registerFlag(&keys[2], replacement);

        // Remove entries at the front and middle to exercise swap-and-pop.
        wd.unregister(&keys[0]);
        wd.unregister(&keys[3]);
        wd.unregister(&keys[5]);

        // Remaining swapped-in key (keys[7]) must still arm and fire cleanly.
        wd.arm(&keys[7], 60);
        QTRY_VERIFY_WITH_TIMEOUT(flags[7]->load(std::memory_order_relaxed), 2000);
        QVERIFY(!flags[2]->load(std::memory_order_relaxed));
        QVERIFY(!replacement->load(std::memory_order_relaxed));

        for (std::size_t i = 0; i < keys.size(); ++i) {
            wd.unregister(&keys[i]);
        }
    }

    void marshalAsciiBoundaryNonAsciiCyclesAndDepth()
    {
        LuauEngine engine;
        QString error;
        QVERIFY2(engine.init(&error), qPrintable(error));
        engine.sandbox();

        const QByteArray script = QByteArrayLiteral(
            "return {\n"
            "  ['café'] = 99,\n"
            "  [string.rep('k', 255)] = 255,\n"
            "  [string.rep('m', 256)] = 256,\n"
            "  ['nul\\0key'] = 77,\n"
            "  echo = function(x) return x end,\n"
            "  cycle = function()\n"
            "    local t = { name = 'root' }\n"
            "    t.self = t\n"
            "    return t\n"
            "  end,\n"
            "  deep = function(levels)\n"
            "    local t = { leaf = 1 }\n"
            "    for i = 1, levels do\n"
            "      t = { child = t }\n"
            "    end\n"
            "    return t\n"
            "  end,\n"
            "  numKeys = function()\n"
            "    local t = {}\n"
            "    t[100] = 'hundred'\n"
            "    t['alpha'] = 'a'\n"
            "    return t\n"
            "  end,\n"
            "}\n");
        const int mod = engine.loadModule(QStringLiteral("dod_marshal"), script, &error);
        QVERIFY2(mod >= 0, qPrintable(error));

        // Non-ASCII, 255/256-byte boundary, and embedded-NUL getField() lookups.
        QCOMPARE(engine.moduleField(mod, QString::fromUtf8("caf\xc3\xa9")).toLongLong(), 99);
        QCOMPARE(engine.moduleField(mod, QString(255, QLatin1Char('k'))).toLongLong(), 255);
        QCOMPARE(engine.moduleField(mod, QString(256, QLatin1Char('m'))).toLongLong(), 256);
        const QString nulKey = QStringLiteral("nul") + QChar(u'\0') + QStringLiteral("key");
        QCOMPARE(engine.moduleField(mod, nulKey).toLongLong(), 77);

        // ASCII lengths around the 255/256-byte stack thresholds (both values and
        // keys) plus non-ASCII and embedded NUL.
        const QString s255(255, QLatin1Char('a'));
        const QString s256(256, QLatin1Char('b'));
        const QString s257(257, QLatin1Char('c'));
        const QString utf8Str = QString::fromUtf8("caf\xc3\xa9-\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
        const QString nulStr = QStringLiteral("ab") + QChar(u'\0') + QStringLiteral("cd");
        const QStringList strList = {s255, s256, s257, utf8Str, nulStr};

        QVariantMap payload;
        payload.insert(QStringLiteral("s255"), s255);
        payload.insert(QStringLiteral("s256"), s256);
        payload.insert(QStringLiteral("s257"), s257);
        payload.insert(s255, 255);
        payload.insert(s256, 256);
        payload.insert(s257, 257);
        payload.insert(nulKey, 88);
        payload.insert(QString::fromUtf8("k_\xc3\xa9"), utf8Str);
        payload.insert(QStringLiteral("list"), strList);
        payload.insert(QStringLiteral("flag"), true);
        payload.insert(QStringLiteral("i"), 42);
        payload.insert(QStringLiteral("d"), 3.25);

        const auto out = engine.callModule(mod, QStringLiteral("echo"), {payload}, 0);
        QCOMPARE(out.status, LuauEngine::CallStatus::Ok);
        const QVariantMap echoed = out.result.toMap();
        QCOMPARE(echoed.value(QStringLiteral("s255")).toString(), s255);
        QCOMPARE(echoed.value(QStringLiteral("s256")).toString(), s256);
        QCOMPARE(echoed.value(QStringLiteral("s257")).toString(), s257);
        QCOMPARE(echoed.value(s255).toLongLong(), 255);
        QCOMPARE(echoed.value(s256).toLongLong(), 256);
        QCOMPARE(echoed.value(s257).toLongLong(), 257);
        QCOMPARE(echoed.value(nulKey).toLongLong(), 88);
        QCOMPARE(echoed.value(QString::fromUtf8("k_\xc3\xa9")).toString(), utf8Str);
        QCOMPARE(echoed.value(QStringLiteral("flag")).toBool(), true);
        QCOMPARE(echoed.value(QStringLiteral("i")).toLongLong(), 42);
        QCOMPARE(echoed.value(QStringLiteral("d")).toDouble(), 3.25);
        const QVariantList echoedList = echoed.value(QStringLiteral("list")).toList();
        QCOMPARE(echoedList.size(), 5);
        QCOMPARE(echoedList.at(4).toString(), nulStr);

        // Cycle cutting with stack Walk::path.
        const auto cyc = engine.callModule(mod, QStringLiteral("cycle"), {}, 0);
        QCOMPARE(cyc.status, LuauEngine::CallStatus::Ok);
        const QVariantMap cycMap = cyc.result.toMap();
        QCOMPARE(cycMap.value(QStringLiteral("name")).toString(), QStringLiteral("root"));
        QVERIFY(!cycMap.value(QStringLiteral("self")).isValid());

        // Deep nesting past MaxDepth (32) truncates at depth 32 without reaching leaf.
        const auto deep = engine.callModule(mod, QStringLiteral("deep"), {40}, 0);
        QCOMPARE(deep.status, LuauEngine::CallStatus::Ok);
        QVariant cursor = deep.result;
        int depthReached = 0;
        while (cursor.typeId() == QMetaType::QVariantMap) {
            const QVariantMap m = cursor.toMap();
            QVERIFY(!m.contains(QStringLiteral("leaf")));
            QVERIFY(m.contains(QStringLiteral("child")));
            cursor = m.value(QStringLiteral("child"));
            ++depthReached;
        }
        // Depths 0..32 produce 33 nested maps. Depth 33 truncates to an invalid QVariant.
        QCOMPARE(depthReached, 33);
        QVERIFY(!cursor.isValid());

        // Mixed string and non-string keys exercise both lua_next branches safely.
        const auto mixed = engine.callModule(mod, QStringLiteral("numKeys"), {}, 0);
        QCOMPARE(mixed.status, LuauEngine::CallStatus::Ok);
        const QVariantMap mixedMap = mixed.result.toMap();
        QCOMPARE(mixedMap.value(QStringLiteral("100")).toString(), QStringLiteral("hundred"));
        QCOMPARE(mixedMap.value(QStringLiteral("alpha")).toString(), QStringLiteral("a"));
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_SCRIPTING_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and C malloc/realloc inside libPhosphorScripting.so are intercepted.
        {
            LuauWatchdog probeWd;
            int probeKey = 0;
            auto probeFlag = std::make_shared<std::atomic<bool>>(false);
            ScopedAllocCounter probeNew;
            probeWd.registerFlag(&probeKey, probeFlag);
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorScripting.so");
            probeWd.unregister(&probeKey);
        }
        {
            LuauEngine probeEngine;
            ScopedAllocCounter probeMalloc;
            const bool ok = probeEngine.init();
            probeMalloc.stop();
            QVERIFY(ok);
            QVERIFY2(probeMalloc.mallocAllocs() > 0,
                     "Expected cross-DSO malloc/realloc inside libPhosphorScripting.so");
        }

        auto wd = std::make_shared<LuauWatchdog>();
        std::array<int, 8> keys{};
        for (int& k : keys) {
            wd->registerFlag(&k, std::make_shared<std::atomic<bool>>(false));
        }

        // Steady-state LuauWatchdog arm/disarm performs zero heap allocations.
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                const void* key = &keys[static_cast<std::size_t>(i & 7)];
                wd->arm(key, 50);
                wd->disarm(key);
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
        }

        LuauEngine engine(wd);
        QString error;
        QVERIFY2(engine.init(&error), qPrintable(error));
        engine.sandbox();
        const int mod =
            engine.loadModule(QStringLiteral("zero_alloc"),
                              QByteArrayLiteral("return { count = 7, inc = function(x) return x + 1 end }"), &error);
        QVERIFY2(mod >= 0, qPrintable(error));

        const QString fnKey = QStringLiteral("inc");
        const QString fieldKey = QStringLiteral("count");
        const QVariantList args = {QVariant(41)};

        // Warm one call so internal VM state is settled.
        QCOMPARE(engine.callModule(mod, fnKey, args, 50).result.toLongLong(), 42);

        // Steady-state hasFunction(), numeric moduleField(), and scalar callModule()
        // with an active watchdog perform zero heap allocations.
        {
            qint64 sink = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                sink += engine.hasFunction(mod, fnKey) ? 1 : 0;
                sink += engine.moduleField(mod, fieldKey).toLongLong();
                const auto outcome = engine.callModule(mod, fnKey, args, 50);
                sink += outcome.result.toLongLong();
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sink, qint64(64) * (1 + 7 + 42));
        }

        for (int& k : keys) {
            wd->unregister(&k);
        }
#endif
    }
};

QTEST_GUILESS_MAIN(TestScriptingDoD)
#include "test_scripting_dod.moc"
