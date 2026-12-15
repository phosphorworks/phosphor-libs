// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayoutApi/AspectRatioClass.h>
#include <PhosphorLayoutApi/CompositeLayoutSource.h>
#include <PhosphorLayoutApi/ILayoutSource.h>
#include <PhosphorLayoutApi/ILayoutSourceFactory.h>
#include <PhosphorLayoutApi/LayoutId.h>
#include <PhosphorLayoutApi/LayoutPreview.h>
#include <PhosphorLayoutApi/LayoutSourceBundle.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QRectF>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QStringView>
#include <QTest>
#include <QVector>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <utility>

#if !defined(Q_MOC_RUN)
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHORLAYOUTAPI_DOD_SANITIZER_ACTIVE 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHORLAYOUTAPI_DOD_SANITIZER_ACTIVE 1
#endif
#endif

#if !defined(Q_MOC_RUN) && !defined(PHOSPHORLAYOUTAPI_DOD_SANITIZER_ACTIVE)                                            \
    && (defined(__linux__) || defined(__GLIBC__))
#define PHOSPHORLAYOUTAPI_DOD_ALLOC_INTERPOSE 1
#include <dlfcn.h>
#endif

#if defined(PHOSPHORLAYOUTAPI_DOD_ALLOC_INTERPOSE)
namespace {

thread_local int g_allocTrackDepth = 0;
thread_local std::uint64_t g_trackedNewAllocs = 0;
thread_local std::uint64_t g_trackedMallocAllocs = 0;

struct ScopedAllocCounter
{
    ScopedAllocCounter() noexcept
    {
        if (g_allocTrackDepth == 0) {
            g_trackedNewAllocs = 0;
            g_trackedMallocAllocs = 0;
        }
        ++g_allocTrackDepth;
    }
    ~ScopedAllocCounter() noexcept
    {
        --g_allocTrackDepth;
    }
    ScopedAllocCounter(const ScopedAllocCounter&) = delete;
    ScopedAllocCounter& operator=(const ScopedAllocCounter&) = delete;

    [[nodiscard]] std::uint64_t newAllocs() const noexcept
    {
        return g_trackedNewAllocs;
    }
    [[nodiscard]] std::uint64_t mallocAllocs() const noexcept
    {
        return g_trackedMallocAllocs;
    }
    [[nodiscard]] std::uint64_t totalAllocs() const noexcept
    {
        return g_trackedNewAllocs + g_trackedMallocAllocs;
    }
};

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);
using PosixMemalignFn = int (*)(void**, std::size_t, std::size_t);
using AlignedAllocFn = void* (*)(std::size_t, std::size_t);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;

// 0 = uninitialized, 1 = resolving, 2 = ready.
std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

constexpr std::size_t kBootstrapBytes = 65536;
alignas(std::max_align_t) unsigned char g_bootstrapArena[kBootstrapBytes];
std::atomic<std::size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* p) noexcept
{
    const auto addr = reinterpret_cast<std::uintptr_t>(p);
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapArena);
    return addr >= base && addr < base + kBootstrapBytes;
}

void* bootstrapAlloc(std::size_t size, std::size_t align) noexcept
{
    if (align < alignof(std::max_align_t)) {
        align = alignof(std::max_align_t);
    }
    if ((align & (align - 1)) != 0) {
        return nullptr;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapArena);
    std::size_t cur = g_bootstrapOffset.load(std::memory_order_relaxed);
    for (;;) {
        const std::uintptr_t addr = base + cur;
        const std::size_t rem = static_cast<std::size_t>(addr & (align - 1));
        const std::size_t pad = rem == 0 ? 0 : (align - rem);
        if (pad > kBootstrapBytes - cur) {
            return nullptr;
        }
        const std::size_t aligned = cur + pad;
        if (size > kBootstrapBytes - aligned) {
            return nullptr;
        }
        if (g_bootstrapOffset.compare_exchange_weak(cur, aligned + size, std::memory_order_relaxed)) {
            return g_bootstrapArena + aligned;
        }
    }
}

void resolveRealAllocators() noexcept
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
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        t_resolving = false;
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree || !g_realPosixMemalign
            || !g_realAlignedAlloc) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) {
            if (t_resolving) {
                return;
            }
        }
    }
}

__attribute__((constructor(101))) void initAllocInterposer() noexcept
{
    resolveRealAllocators();
}

void* checkedMalloc(std::size_t size, bool countAsNew) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size == 0 ? 1 : size, alignof(std::max_align_t));
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        if (countAsNew) {
            ++g_trackedNewAllocs;
        } else {
            ++g_trackedMallocAllocs;
        }
    }
    return g_realMalloc(size == 0 ? 1 : size);
}

void* checkedAlignedAlloc(std::size_t alignment, std::size_t size, bool countAsNew) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size == 0 ? 1 : size, alignment);
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        if (countAsNew) {
            ++g_trackedNewAllocs;
        } else {
            ++g_trackedMallocAllocs;
        }
    }
    const std::size_t reqSize = size == 0 ? 1 : size;
    if (g_realPosixMemalign) {
        const std::size_t effAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
        void* p = nullptr;
        if (g_realPosixMemalign(&p, effAlign, reqSize) == 0) {
            return p;
        }
        return nullptr;
    }
    if (g_realAlignedAlloc) {
        return g_realAlignedAlloc(alignment, reqSize);
    }
    return g_realMalloc(reqSize);
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    return checkedMalloc(size, false);
}

__attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > std::numeric_limits<std::size_t>::max() / nmemb) {
                return nullptr;
            }
            const std::size_t total = nmemb * size;
            void* p = bootstrapAlloc(total == 0 ? 1 : total, alignof(std::max_align_t));
            if (p && total > 0) {
                std::memset(p, 0, total);
            }
            return p;
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        ++g_trackedMallocAllocs;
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
            void* p = bootstrapAlloc(size, alignof(std::max_align_t));
            if (p && ptr && isBootstrapPtr(ptr)) {
                const auto src = static_cast<const unsigned char*>(ptr);
                const auto dst = static_cast<const unsigned char*>(p);
                const std::size_t avail = dst > src ? static_cast<std::size_t>(dst - src) : 0;
                const std::size_t copyLen = size < avail ? size : avail;
                if (copyLen > 0) {
                    std::memmove(p, ptr, copyLen);
                }
            }
            return p;
        }
        resolveRealAllocators();
    }
    if (ptr && isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (g_allocTrackDepth > 0) {
            ++g_trackedMallocAllocs;
        }
        void* p = g_realMalloc(size);
        if (p) {
            const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapArena);
            const auto off = reinterpret_cast<std::uintptr_t>(ptr) - base;
            const std::size_t avail = kBootstrapBytes - static_cast<std::size_t>(off);
            std::memcpy(p, ptr, size < avail ? size : avail);
        }
        return p;
    }
    if (g_allocTrackDepth > 0 && size > 0) {
        ++g_trackedMallocAllocs;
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
        resolveRealAllocators();
    }
    g_realFree(ptr);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, std::size_t alignment,
                                                          std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
                return EINVAL;
            }
            void* p = bootstrapAlloc(size == 0 ? 1 : size, alignment);
            if (!p) {
                return ENOMEM;
            }
            *memptr = p;
            return 0;
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        ++g_trackedMallocAllocs;
    }
    return g_realPosixMemalign(memptr, alignment, size);
}

__attribute__((visibility("default"))) void* aligned_alloc(std::size_t alignment, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size == 0 ? 1 : size, alignment);
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        ++g_trackedMallocAllocs;
    }
    return g_realAlignedAlloc(alignment, size);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    void* p = checkedMalloc(size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    void* p = checkedMalloc(size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size, true);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size, true);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t al)
{
    void* p = checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t al)
{
    void* p = checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t al,
                                                          const std::nothrow_t&) noexcept
{
    return checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t al,
                                                            const std::nothrow_t&) noexcept
{
    return checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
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

__attribute__((visibility("default"))) void operator delete(void* ptr, const std::nothrow_t&) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, const std::nothrow_t&) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t,
                                                              const std::nothrow_t&) noexcept
{
    free(ptr);
}
#endif

using namespace PhosphorLayout;

namespace {

class StubSource : public ILayoutSource
{
    Q_OBJECT
public:
    explicit StubSource(QString id, QObject* parent = nullptr)
        : ILayoutSource(parent)
    {
        LayoutPreview p;
        p.id = std::move(id);
        p.displayName = p.id;
        p.zones = {QRectF(0.0, 0.0, 1.0, 1.0)};
        p.zoneCount = 1;
        m_previews.append(std::move(p));
    }

    QVector<LayoutPreview> availableLayouts() const override
    {
        return m_previews;
    }

    LayoutPreview previewAt(const QString& id, int, const QSize&) override
    {
        for (const LayoutPreview& p : m_previews) {
            if (p.id == id) {
                return p;
            }
        }
        return {};
    }

    void triggerChange()
    {
        Q_EMIT contentsChanged();
    }

private:
    QVector<LayoutPreview> m_previews;
};

class FreshSource : public ILayoutSource
{
    Q_OBJECT
public:
    explicit FreshSource(QString id, QObject* parent = nullptr)
        : ILayoutSource(parent)
        , m_id(std::move(id))
    {
    }

    QVector<LayoutPreview> availableLayouts() const override
    {
        QVector<LayoutPreview> fresh;
        LayoutPreview p;
        p.id = m_id;
        p.displayName = m_id;
        p.zones = {QRectF(0.0, 0.0, 1.0, 1.0)};
        p.zoneCount = 1;
        fresh.append(std::move(p));
        return fresh;
    }

    LayoutPreview previewAt(const QString& id, int, const QSize&) override
    {
        return id == m_id ? availableLayouts().at(0) : LayoutPreview{};
    }

private:
    QString m_id;
};

class StubFactory : public ILayoutSourceFactory
{
public:
    explicit StubFactory(QString name)
        : m_name(std::move(name))
    {
    }
    QString name() const override
    {
        return m_name;
    }
    std::unique_ptr<ILayoutSource> create() override
    {
        return std::make_unique<StubSource>(m_name + QStringLiteral(":0"));
    }

private:
    QString m_name;
};

} // namespace

class TestLayoutApiDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void compositeParallelConnectionsAndLifecycle()
    {
        CompositeLayoutSource composite;
        QSignalSpy changedSpy(&composite, &ILayoutSource::contentsChanged);

        // Create 10 sources to exercise the > 8 stack-buffer spill in setSources().
        std::array<std::unique_ptr<StubSource>, 10> sources;
        QVector<ILayoutSource*> input;
        input.append(nullptr);
        for (int i = 0; i < 10; ++i) {
            sources[static_cast<std::size_t>(i)] = std::make_unique<StubSource>(QStringLiteral("src_%1").arg(i));
            input.append(sources[static_cast<std::size_t>(i)].get());
            if (i == 3) {
                // Duplicate pointer must be filtered out.
                input.append(sources[3].get());
            }
        }
        composite.setSources(input);
        QCOMPARE(changedSpy.count(), 1);
        const QVector<LayoutPreview> all = composite.availableLayouts();
        QCOMPARE(all.size(), 10);
        for (int i = 0; i < 10; ++i) {
            QCOMPARE(all.at(i).id, QStringLiteral("src_%1").arg(i));
        }

        // No-op setSources() must not emit contentsChanged.
        composite.setSources(input);
        QCOMPARE(changedSpy.count(), 1);

        // Child signal forwarding works.
        sources[5]->triggerChange();
        QCOMPARE(changedSpy.count(), 2);

        // removeSource() disconnects only that source and preserves order.
        composite.removeSource(sources[5].get());
        QCOMPARE(changedSpy.count(), 3);
        sources[5]->triggerChange();
        QCOMPARE(changedSpy.count(), 3);
        QCOMPARE(composite.availableLayouts().size(), 9);

        // Deleting a child while attached auto-drops it cleanly and emits contentsChanged.
        sources[2].reset();
        QCOMPARE(changedSpy.count(), 4);
        QCOMPARE(composite.availableLayouts().size(), 8);
        QCOMPARE(composite.previewAt(QStringLiteral("src_2")).id, QString());
        QCOMPARE(composite.previewAt(QStringLiteral("src_7")).id, QStringLiteral("src_7"));
        QCOMPARE(composite.previewAt(QString()).id, QString());

        // Shifted source (index changed after removing index 5 and destroying index 2)
        // still forwards contentsChanged() through its aligned handle.
        sources[7]->triggerChange();
        QCOMPARE(changedSpy.count(), 5);

        // Replace non-empty source list via setSources() with 1 source (exercises
        // old-connection teardown, <= 8 stack filter, and single-source fast path).
        composite.setSources({sources[7].get()});
        QCOMPARE(changedSpy.count(), 6);
        const QVector<LayoutPreview> singleList = composite.availableLayouts();
        QCOMPARE(singleList.size(), 1);
        QCOMPARE(singleList.at(0).id, QStringLiteral("src_7"));
        // Dropped source stops forwarding.
        sources[0]->triggerChange();
        QCOMPARE(changedSpy.count(), 6);
        // Retained source still forwards.
        sources[7]->triggerChange();
        QCOMPARE(changedSpy.count(), 7);

        // clearSources() disconnects remaining source and emits contentsChanged once.
        composite.clearSources();
        QCOMPARE(changedSpy.count(), 8);
        QVERIFY(composite.availableLayouts().isEmpty());
        sources[7]->triggerChange();
        QCOMPARE(changedSpy.count(), 8);

        // Multi-source aggregation over cached (shared) and freshly built (detached) vectors.
        FreshSource freshSource(QStringLiteral("fresh_0"));
        composite.setSources({sources[0].get(), &freshSource});
        QCOMPARE(changedSpy.count(), 9);
        const QVector<LayoutPreview> twoList = composite.availableLayouts();
        QCOMPARE(twoList.size(), 2);
        QCOMPARE(twoList.at(0).id, QStringLiteral("src_0"));
        QCOMPARE(twoList.at(1).id, QStringLiteral("fresh_0"));

        // clearSourcesSilent() drops remaining sources without emitting contentsChanged.
        composite.clearSourcesSilent();
        QCOMPARE(changedSpy.count(), 9);
        QVERIFY(composite.availableLayouts().isEmpty());
        sources[0]->triggerChange();
        QCOMPARE(changedSpy.count(), 9);
    }

    void layoutSourceBundleAndViewHelpers()
    {
        LayoutSourceBundle bundle;
        bundle.addFactory(std::make_unique<StubFactory>(QStringLiteral("manual")));
        bundle.addFactory(std::make_unique<StubFactory>(QStringLiteral("autotile")));
        bundle.build();
        QVERIFY(bundle.composite() != nullptr);
        QVERIFY(bundle.source(QStringLiteral("manual")) != nullptr);
        QCOMPARE(bundle.composite()->availableLayouts().size(), 2);

        // LayoutId QStringView overloads.
        const QString autoId = LayoutId::makeAutotileId(QStringLiteral("bsp"));
        QVERIFY(LayoutId::isAutotile(QStringView(autoId)));
        QCOMPARE(LayoutId::extractAlgorithmIdView(QStringView(autoId)), QStringView(u"bsp"));
        QCOMPARE(LayoutId::extractAlgorithmIdView(QStringView(u"autotile:")), QStringView());

        const QString scrollBare = QStringLiteral("scrolling:");
        const QString scrollTpl = LayoutId::makeScrollingId(QStringLiteral("{uuid-1}"));
        QVERIFY(LayoutId::isScrolling(QStringView(scrollBare)));
        QVERIFY(!LayoutId::isScrolling(QStringView(scrollTpl)));
        QVERIFY(LayoutId::isScrollingFamily(QStringView(scrollBare)));
        QVERIFY(LayoutId::isScrollingFamily(QStringView(scrollTpl)));
        QCOMPARE(LayoutId::extractTemplateIdView(QStringView(scrollTpl)), QStringView(u"{uuid-1}"));
        QCOMPARE(LayoutId::extractTemplateIdView(QStringView(scrollBare)), QStringView());

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("non-autotile")));
        QCOMPARE(LayoutId::extractAlgorithmIdView(QStringView(u"manual-uuid")), QStringView());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("non-scrolling")));
        QCOMPARE(LayoutId::extractTemplateIdView(QStringView(u"manual-uuid")), QStringView());

        // AspectRatioClass fromJsonValue and QStringView fromString.
        const QJsonObject obj =
            QJsonDocument::fromJson(
                R"({"s":"standard","u":"ultrawide","su":"super-ultrawide","p":"portrait","a":"any","i":3,"oob":99,"bad":"x"})")
                .object();
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("s"))), AspectRatioClass::Standard);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("u"))), AspectRatioClass::Ultrawide);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("su"))), AspectRatioClass::SuperUltrawide);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("p"))), AspectRatioClass::Portrait);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("a"))), AspectRatioClass::Any);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("i"))), AspectRatioClass::SuperUltrawide);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("oob"))), AspectRatioClass::Any);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("bad"))), AspectRatioClass::Any);
        QCOMPARE(ScreenClassification::fromJsonValue(obj.value(QLatin1String("missing"))), AspectRatioClass::Any);
        QCOMPARE(ScreenClassification::fromString(QStringView(u"ultrawide")), AspectRatioClass::Ultrawide);
    }

    void hotPathsZeroHeapAllocations()
    {
#if defined(PHOSPHORLAYOUTAPI_DOD_ALLOC_INTERPOSE)
        // Positive control 1: verify C++ operator new inside libPhosphorLayoutApi.so
        // routes through our interposer (LayoutSourceBundle constructor allocates Registry).
        {
            ScopedAllocCounter probeNew;
            LayoutSourceBundle probeBundle;
            QVERIFY(probeNew.newAllocs() > 0);
            QCOMPARE(probeBundle.composite(), nullptr);
        }
        // Positive control 2: verify C malloc inside libPhosphorLayoutApi.so
        // routes through our interposer (CompositeLayoutSource::addSource grows QVector).
        {
            StubSource s(QStringLiteral("probe"));
            CompositeLayoutSource probeComposite;
            ScopedAllocCounter probeMalloc;
            probeComposite.addSource(&s);
            QVERIFY(probeMalloc.mallocAllocs() > 0);
        }

        // Prepare 8 sources for stack-allocated no-op setSources().
        std::array<std::unique_ptr<StubSource>, 8> owned;
        QVector<ILayoutSource*> raw;
        raw.reserve(8);
        for (int i = 0; i < 8; ++i) {
            owned[static_cast<std::size_t>(i)] = std::make_unique<StubSource>(QStringLiteral("s%1").arg(i));
            raw.append(owned[static_cast<std::size_t>(i)].get());
        }
        CompositeLayoutSource composite8;
        composite8.setSources(raw);

        StubSource single(QStringLiteral("only"));
        CompositeLayoutSource composite1;
        composite1.addSource(&single);

        const QJsonObject obj = QJsonDocument::fromJson(R"({"u":"ultrawide","p":"portrait"})").object();
        const QJsonValue vUltra = obj.value(QLatin1String("u"));
        const QJsonValue vPort = obj.value(QLatin1String("p"));
        const QString autoId = QStringLiteral("autotile:master-stack");
        const QString scrollId = QStringLiteral("scrolling:{1234}");

        ScopedAllocCounter counter;
        int sink = 0;
        for (int i = 0; i < 64; ++i) {
            composite8.setSources(raw);
            const QVector<LayoutPreview> singleList = composite1.availableLayouts();
            sink += static_cast<int>(singleList.size());
            sink += static_cast<int>(ScreenClassification::fromJsonValue(vUltra));
            sink += static_cast<int>(ScreenClassification::fromJsonValue(vPort));
            sink += static_cast<int>(LayoutId::extractAlgorithmIdView(QStringView(autoId)).size());
            sink += static_cast<int>(LayoutId::extractTemplateIdView(QStringView(scrollId)).size());
        }
        QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
        QCOMPARE(sink, 64 * (1 + 2 + 4 + 12 + 6));
#else
        QSKIP("Allocator interposition disabled under sanitizer or non-Linux platform");
#endif
    }
};

QTEST_GUILESS_MAIN(TestLayoutApiDoD)

#include "test_layout_api_dod.moc"
