// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRegistry/AbiStamp.h>
#include <PhosphorRegistry/IFactoryBase.h>
#include <PhosphorRegistry/PathKeyedOverrides.h>
#include <PhosphorRegistry/PluginCatalog.h>
#include <PhosphorRegistry/Registry.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringView>
#include <QVersionNumber>
#include <QtTest/QtTest>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <new>

using namespace PhosphorRegistry;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_REGISTRY_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_REGISTRY_HAS_SANITIZER 1
#else
#define PHOSPHOR_REGISTRY_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_REGISTRY_HAS_SANITIZER 0
#endif

#ifndef Q_MOC_RUN
#if !PHOSPHOR_REGISTRY_HAS_SANITIZER

namespace {

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);

std::atomic<MallocFn> g_realMalloc{nullptr};
std::atomic<CallocFn> g_realCalloc{nullptr};
std::atomic<ReallocFn> g_realRealloc{nullptr};
std::atomic<FreeFn> g_realFree{nullptr};
// 0 = uninitialized, 1 = resolving, 2 = ready.
std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

alignas(16) unsigned char g_bootstrapBuf[16384];
std::atomic<std::size_t> g_bootstrapOff{0};

bool isBootstrapPtr(const void* p) noexcept
{
    const auto addr = reinterpret_cast<std::uintptr_t>(p);
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    return addr >= base && addr < base + sizeof(g_bootstrapBuf);
}

void* bootstrapAllocAligned(std::size_t size, std::size_t alignment) noexcept
{
    const std::size_t effAlign = alignment < 16U ? 16U : alignment;
    const std::size_t bytes = size == 0 ? 1U : size;
    if (bytes > sizeof(g_bootstrapBuf)) {
        return nullptr;
    }
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    std::size_t cur = g_bootstrapOff.load(std::memory_order_relaxed);
    for (;;) {
        const std::uintptr_t addr = (base + cur + effAlign - 1U) & ~(effAlign - 1U);
        const std::size_t alignedOff = static_cast<std::size_t>(addr - base);
        if (alignedOff > sizeof(g_bootstrapBuf) - bytes) {
            return nullptr;
        }
        const std::size_t next = alignedOff + bytes;
        if (g_bootstrapOff.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return reinterpret_cast<void*>(addr);
        }
    }
}

void* bootstrapAlloc(std::size_t size) noexcept
{
    return bootstrapAllocAligned(size, 16U);
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2 || t_resolving) {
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
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
}

__attribute__((constructor(101))) void preResolveAllocators() noexcept
{
    resolveAllocators();
}

thread_local bool t_countAllocs = false;
thread_local std::uint64_t t_newCount = 0;
thread_local std::uint64_t t_mallocCount = 0;

struct ScopedAllocCounter
{
    ScopedAllocCounter() noexcept
    {
        resolveAllocators();
        t_newCount = 0;
        t_mallocCount = 0;
        t_countAllocs = true;
    }
    ~ScopedAllocCounter() noexcept
    {
        t_countAllocs = false;
    }
    void stop() noexcept
    {
        t_countAllocs = false;
    }
    std::uint64_t newAllocs() const noexcept
    {
        return t_newCount;
    }
    std::uint64_t mallocAllocs() const noexcept
    {
        return t_mallocCount;
    }
    std::uint64_t totalAllocs() const noexcept
    {
        return t_newCount + t_mallocCount;
    }
};

} // namespace

extern "C" __attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realMalloc.load(std::memory_order_relaxed)(size);
}

extern "C" __attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > SIZE_MAX / nmemb) {
                return nullptr;
            }
            const std::size_t total = nmemb * size;
            void* p = bootstrapAlloc(total);
            if (p) {
                std::memset(p, 0, total);
            }
            return p;
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realCalloc.load(std::memory_order_relaxed)(nmemb, size);
}

extern "C" __attribute__((visibility("default"))) void* realloc(void* ptr, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (size == 0) {
                return nullptr;
            }
            void* fresh = bootstrapAlloc(size);
            if (fresh && ptr && isBootstrapPtr(ptr)) {
                const std::size_t avail = static_cast<std::size_t>(static_cast<const unsigned char*>(fresh)
                                                                   - static_cast<const unsigned char*>(ptr));
                std::memmove(fresh, ptr, size < avail ? size : avail);
            }
            return fresh;
        }
        resolveAllocators();
    }
    if (isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (t_countAllocs) {
            ++t_mallocCount;
        }
        void* fresh = g_realMalloc.load(std::memory_order_relaxed)(size);
        if (fresh) {
            const std::size_t avail =
                static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf)) - static_cast<unsigned char*>(ptr));
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realRealloc.load(std::memory_order_relaxed)(ptr, size);
}

extern "C" __attribute__((visibility("default"))) void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        resolveAllocators();
    }
    g_realFree.load(std::memory_order_relaxed)(ptr);
}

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
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = g_realMalloc.load(std::memory_order_relaxed)(size == 0 ? 1 : size);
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
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    return g_realMalloc.load(std::memory_order_relaxed)(size == 0 ? 1 : size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    const std::size_t a = static_cast<std::size_t>(align);
    const std::size_t effectiveAlign = a < sizeof(void*) ? sizeof(void*) : a;
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, effectiveAlign);
            if (!p) {
                std::abort();
            }
            return p;
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    if (posix_memalign(&p, effectiveAlign, size == 0 ? 1 : size) != 0) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    const std::size_t a = static_cast<std::size_t>(align);
    const std::size_t effectiveAlign = a < sizeof(void*) ? sizeof(void*) : a;
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, effectiveAlign);
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    if (posix_memalign(&p, effectiveAlign, size == 0 ? 1 : size) != 0) {
        return nullptr;
    }
    return p;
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
        resolveAllocators();
    }
    g_realFree.load(std::memory_order_relaxed)(ptr);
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

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept
{
    return ::operator new(size, tag);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t& tag) noexcept
{
    return ::operator new(size, align, tag);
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

#endif // !PHOSPHOR_REGISTRY_HAS_SANITIZER
#endif // Q_MOC_RUN

class TestFactory final : public IFactoryBase
{
public:
    explicit TestFactory(QString id, int tag = 0)
        : m_id(std::move(id))
        , m_tag(tag)
    {
    }
    QString id() const override
    {
        return m_id;
    }
    QString displayName() const override
    {
        return m_id;
    }
    int tag() const
    {
        return m_tag;
    }

private:
    QString m_id;
    int m_tag = 0;
};

struct TestPayload
{
    int value = 0;
    bool operator==(const TestPayload& other) const = default;
};

class TestRegistryDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void registryForEachSnapshotSurvivesMutationsDuringIteration()
    {
        Registry<TestFactory> reg;
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("a"), 1), QStringLiteral("owner1"));
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("b"), 2), QStringLiteral("owner2"));
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("c"), 3), QStringLiteral("owner1"));

        QStringList visited;
        reg.forEach([&](const std::shared_ptr<TestFactory>& f) {
            visited.append(f->id());
            if (f->id() == QStringLiteral("a")) {
                reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("d"), 4));
                reg.unregisterByOwner(QStringLiteral("owner1"));
            }
        });

        // The snapshot must visit the original entries in registration order
        // without observing mutations made inside the visitor.
        const QStringList expectedVisited{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")};
        QCOMPARE(visited, expectedVisited);
        const QStringList expectedAfter{QStringLiteral("b"), QStringLiteral("d")};
        QCOMPARE(reg.ids(), expectedAfter);
        QVERIFY(!reg.contains(QStringLiteral("a")));
        QVERIFY(reg.contains(QStringLiteral("b")));
        QVERIFY(!reg.contains(QStringLiteral("c")));
        QVERIFY(reg.contains(QStringLiteral("d")));
        const auto fb = reg.factory(QStringLiteral("b"));
        const auto fd = reg.factory(QStringLiteral("d"));
        QVERIFY(fb != nullptr);
        QVERIFY(fd != nullptr);
        QCOMPARE(fb->tag(), 2);
        QCOMPARE(fd->tag(), 4);
    }

    void registryUnregisterByOwnerCompactionAndIndexIntegrity()
    {
        Registry<TestFactory> reg;
        QStringList unregisteredSignals;
        connect(reg.notifier(), &RegistryNotifier::factoryUnregistered, this, [&](const QString& id) {
            unregisteredSignals.append(id);
        });

        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("k0"), 0), QStringLiteral("drop"));
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("k1"), 1), QStringLiteral("keep"));
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("k2"), 2), QStringLiteral("drop"));
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("k3"), 3), QStringLiteral("keep"));
        reg.registerFactory(std::make_shared<TestFactory>(QStringLiteral("k4"), 4), QStringLiteral("drop"));

        // Non-matching owner leaves the registry untouched.
        QCOMPARE(reg.unregisterByOwner(QStringLiteral("nobody")), 0);
        QCOMPARE(reg.size(), qsizetype(5));

        // Drop interleaved entries and verify registration-order signals and
        // survivor index integrity.
        QCOMPARE(reg.unregisterByOwner(QStringLiteral("drop")), 3);
        QCOMPARE(unregisteredSignals, (QStringList{QStringLiteral("k0"), QStringLiteral("k2"), QStringLiteral("k4")}));
        QCOMPARE(reg.ids(), (QStringList{QStringLiteral("k1"), QStringLiteral("k3")}));
        const auto fk1 = reg.factory(QStringLiteral("k1"));
        const auto fk3 = reg.factory(QStringLiteral("k3"));
        QVERIFY(fk1 != nullptr);
        QVERIFY(fk3 != nullptr);
        QCOMPARE(fk1->tag(), 1);
        QCOMPARE(fk3->tag(), 3);
        QVERIFY(reg.unregisterFactory(QStringLiteral("k1")));
        QCOMPARE(reg.ids(), (QStringList{QStringLiteral("k3")}));
        const auto fk3After = reg.factory(QStringLiteral("k3"));
        QVERIFY(fk3After != nullptr);
        QCOMPARE(fk3After->tag(), 3);

        // Trailing-only match case.
        QCOMPARE(reg.unregisterByOwner(QStringLiteral("keep")), 1);
        QVERIFY(reg.isEmpty());
    }

    void pathKeyedOverridesStringViewLookupAndOrderFreeEquality()
    {
        PathKeyedOverrides<TestPayload> store;
        const QString fullPath = QStringLiteral("window.tiled.active");
        QVERIFY(store.findOverride(QStringView(fullPath)) == nullptr);

        store.setOverride(QStringLiteral("window"), TestPayload{10});
        store.setOverride(QStringLiteral("window.tiled"), TestPayload{20});
        store.setOverride(fullPath, TestPayload{30});

        const TestPayload* p0 = store.findOverride(QStringView(fullPath).left(6));
        const TestPayload* p1 = store.findOverride(QStringView(fullPath).left(12));
        const TestPayload* p2 = store.findOverride(QStringView(fullPath));
        QVERIFY(p0 != nullptr && p0->value == 10);
        QVERIFY(p1 != nullptr && p1->value == 20);
        QVERIFY(p2 != nullptr && p2->value == 30);
        QVERIFY(store.findOverride(QStringView()) == nullptr);
        QVERIFY(store.findOverride(QStringView(u"missing")) == nullptr);

        // Removing the first key must re-index remaining keys cleanly.
        QVERIFY(store.clearOverride(QStringLiteral("window")));
        QVERIFY(store.findOverride(QStringView(fullPath).left(6)) == nullptr);
        const TestPayload* p1After = store.findOverride(QStringView(fullPath).left(12));
        const TestPayload* p2After = store.findOverride(QStringView(fullPath));
        QVERIFY(p1After != nullptr);
        QVERIFY(p2After != nullptr);
        QCOMPARE(p1After->value, 20);
        QCOMPARE(p2After->value, 30);

        PathKeyedOverrides<TestPayload> reordered;
        reordered.setOverride(fullPath, TestPayload{30});
        reordered.setOverride(QStringLiteral("window.tiled"), TestPayload{20});
        QVERIFY(store.sameOverrides(reordered));
        QVERIFY(!store.sameKeyOrder(reordered));
    }

    void abiStampParserEdgeCases()
    {
        auto makeObj = [](const QStringList& entries) {
            QJsonArray arr;
            for (const QString& e : entries) {
                arr.append(e);
            }
            QJsonObject obj;
            obj.insert(QLatin1String(AbiStampKey), arr);
            return obj;
        };

        // Valid entry with all allowed repo punctuation (_ . + -).
        {
            QString err;
            const auto parsed = parseAbiStamp(makeObj({QStringLiteral("Repo_1.2+a-b 12.34")}), &err);
            QVERIFY2(parsed.has_value(), qUtf8Printable(err));
            QCOMPARE(parsed->size(), qsizetype(1));
            QCOMPARE(parsed->at(0).repository, QStringLiteral("Repo_1.2+a-b"));
            QCOMPARE(parsed->at(0).version, QVersionNumber(12, 34));
        }

        // Malformed entries must all be rejected.
        for (const QString& bad : {
                 QString(),
                 QStringLiteral(" 1.0"),
                 QStringLiteral("Repo "),
                 QStringLiteral("Repo  1.0"),
                 QStringLiteral("Repo 1.0\n"),
                 QStringLiteral("Repo .1"),
                 QStringLiteral("Repo 1."),
                 QStringLiteral("Repo 1..0"),
                 QStringLiteral("Repo 1"),
                 QStringLiteral("Repo 1.0.0"),
                 QStringLiteral("Repo! 1.0"),
                 QStringLiteral("Repo 1.a"),
             }) {
            QString err;
            const auto parsed = parseAbiStamp(makeObj({bad}), &err);
            QVERIFY2(!parsed.has_value(), qUtf8Printable(bad));
            QVERIFY(!err.isEmpty());
        }
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_REGISTRY_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and Qt/C malloc inside libPhosphorRegistry.so are intercepted.
        {
            ScopedAllocCounter probeNew;
            PluginCatalog catalog(PluginSeam{QStringLiteral("bar-widget"), QStringLiteral("org.test.Seam/1"), 1});
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorRegistry.so");
            QCOMPARE(catalog.seam().apiVersion, 1);
        }
        {
            QJsonArray arr;
            arr.append(QStringLiteral("PhosphorLibs 0.4"));
            QJsonObject meta;
            meta.insert(QLatin1String(AbiStampKey), arr);
            ScopedAllocCounter probeMalloc;
            const auto parsed = parseAbiStamp(meta);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorRegistry.so");
            QVERIFY(parsed.has_value());
        }

        Registry<TestFactory> reg;
        for (int i = 0; i < 16; ++i) {
            const QString id = QStringLiteral("f%1").arg(i);
            reg.registerFactory(std::make_shared<TestFactory>(id, i + 1));
        }
        const QString hitId = QStringLiteral("f7");
        const QString missId = QStringLiteral("missing");

        PathKeyedOverrides<TestPayload> overrides;
        PathKeyedOverrides<TestPayload> sameOrder;
        PathKeyedOverrides<TestPayload> revOrder;
        const QString deepPath = QStringLiteral("window.tiled.active");
        overrides.setOverride(QStringLiteral("window"), TestPayload{1});
        overrides.setOverride(QStringLiteral("window.tiled"), TestPayload{2});
        overrides.setOverride(deepPath, TestPayload{3});
        sameOrder.setOverride(QStringLiteral("window"), TestPayload{1});
        sameOrder.setOverride(QStringLiteral("window.tiled"), TestPayload{2});
        sameOrder.setOverride(deepPath, TestPayload{3});
        revOrder.setOverride(deepPath, TestPayload{3});
        revOrder.setOverride(QStringLiteral("window.tiled"), TestPayload{2});
        revOrder.setOverride(QStringLiteral("window"), TestPayload{1});

        const QList<RepositoryVersion> stamp = {
            {QStringLiteral("PhosphorLibs"), QVersionNumber(0, 4), QString()},
        };
        const QList<RepositoryVersion> loaded = {
            {QStringLiteral("PhosphorLibs"), QVersionNumber(0, 4), QStringLiteral("/usr/lib/libPhosphorRegistry.so")},
        };

        // 1. Registry::factory(), contains(), ids(), forEach()
        {
            qint64 sum = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                sum += reg.contains(hitId) ? 1 : 0;
                sum += reg.contains(missId) ? 1 : 0;
                const auto f = reg.factory(hitId);
                sum += f ? f->tag() : 0;
                sum += reg.ids().size();
                reg.forEach([&sum](const std::shared_ptr<TestFactory>& item) {
                    sum += item->tag();
                });
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sum, qint64(64) * (1 + 8 + 16 + 136));
        }

        // 2. PathKeyedOverrides::findOverride(QStringView / QString), forEachInOrder(),
        // sameOverrides()
        {
            qint64 sum = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                const TestPayload* a = overrides.findOverride(QStringView(deepPath).left(6));
                const TestPayload* b = overrides.findOverride(QStringView(deepPath).left(12));
                const TestPayload* c = overrides.findOverride(deepPath);
                sum += (a ? a->value : 0) + (b ? b->value : 0) + (c ? c->value : 0);
                overrides.forEachInOrder([&sum](const QString&, const TestPayload& p) {
                    sum += p.value;
                });
                sum += overrides.sameOverrides(sameOrder) ? 1 : 0;
                sum += overrides.sameOverrides(revOrder) ? 1 : 0;
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sum, qint64(64) * (6 + 6 + 2));
        }

        // 3. abiMismatch() clean path
        {
            int clean = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                clean += abiMismatch(stamp, loaded).isEmpty() ? 1 : 0;
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(clean, 64);
        }
#endif
    }
};

QTEST_GUILESS_MAIN(TestRegistryDoD)
#include "test_registry_dod.moc"
