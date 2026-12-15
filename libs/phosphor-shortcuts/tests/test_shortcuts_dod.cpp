// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShortcuts/IBackend.h>
#include <PhosphorShortcuts/Registry.h>

#include <QKeySequence>
#include <QLoggingCategory>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QtTest/QtTest>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <memory>
#include <new>

using namespace PhosphorShortcuts;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_SHORTCUTS_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_SHORTCUTS_HAS_SANITIZER 1
#else
#define PHOSPHOR_SHORTCUTS_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_SHORTCUTS_HAS_SANITIZER 0
#endif

#ifndef Q_MOC_RUN
#if !PHOSPHOR_SHORTCUTS_HAS_SANITIZER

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

#endif // !PHOSPHOR_SHORTCUTS_HAS_SANITIZER
#endif // Q_MOC_RUN

class RecordingBackend final : public IBackend
{
    Q_OBJECT
public:
    using IBackend::IBackend;

    void registerShortcut(const QString& id, const QKeySequence&, const QKeySequence&, const QString&, bool) override
    {
        ++registerCount;
        if (recordIds) {
            registeredIds.append(id);
        }
    }
    void updateShortcut(const QString& id, const QKeySequence&, const QKeySequence&) override
    {
        ++updateCount;
        if (recordIds) {
            updatedIds.append(id);
        }
    }
    void unregisterShortcut(const QString& id) override
    {
        ++unregisterCount;
        if (recordIds) {
            unregisteredIds.append(id);
        }
        if (onUnregister) {
            onUnregister(id);
        }
    }
    void flush() override
    {
        ++flushCount;
        Q_EMIT ready();
    }
    void activate(const QString& id)
    {
        Q_EMIT activated(id);
    }

    bool recordIds = true;
    int registerCount = 0;
    int updateCount = 0;
    int unregisterCount = 0;
    int flushCount = 0;
    QStringList registeredIds;
    QStringList updatedIds;
    QStringList unregisteredIds;
    std::function<void(const QString&)> onUnregister;
};

class TestShortcutsDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphor.shortcuts.debug=false\n"
                           "phosphor.shortcuts.info=false"));
    }

    void unbindSwapAndPopPreservesDirtyIndexIntegrity()
    {
        RecordingBackend backend;
        Registry reg(&backend);

        // Bind 4 entries, flush so all 4 are settled and clean.
        const QKeySequence seqA(QStringLiteral("Meta+1"));
        const QKeySequence seqB(QStringLiteral("Meta+2"));
        const QKeySequence seqC(QStringLiteral("Meta+3"));
        const QKeySequence seqD(QStringLiteral("Meta+4"));
        const QKeySequence seqNew(QStringLiteral("Meta+9"));

        reg.bind(QStringLiteral("a"), seqA, QStringLiteral("A"));
        reg.bind(QStringLiteral("b"), seqB, QStringLiteral("B"));
        reg.bind(QStringLiteral("c"), seqC, QStringLiteral("C"));
        reg.bind(QStringLiteral("d"), seqD, QStringLiteral("D"));
        reg.flush();
        backend.registeredIds.clear();
        backend.updatedIds.clear();

        // Case 1: both removed index (0 = "a") and swapped tail (3 = "d") are dirty.
        reg.rebind(QStringLiteral("a"), seqNew);
        reg.rebind(QStringLiteral("d"), seqNew);
        reg.unbind(QStringLiteral("a")); // swaps "d" into index 0
        reg.flush();
        QCOMPARE(backend.updatedIds, QStringList{QStringLiteral("d")});
        QCOMPARE(reg.shortcut(QStringLiteral("d")), seqNew);

        // Case 2: only removed index (1 = "b") is dirty, and tail (2 = "c") is clean.
        backend.updatedIds.clear();
        reg.rebind(QStringLiteral("b"), seqNew);
        reg.unbind(QStringLiteral("b")); // swaps clean "c" into index 1
        reg.flush();
        QVERIFY(backend.updatedIds.isEmpty());
        QCOMPARE(reg.shortcut(QStringLiteral("c")), seqC);

        // Case 3: removed index (0 = "d") is clean, and tail (1 = "c") is dirty.
        reg.rebind(QStringLiteral("c"), seqNew);
        reg.unbind(QStringLiteral("d")); // swaps dirty "c" into index 0
        reg.flush();
        QCOMPARE(backend.updatedIds, QStringList{QStringLiteral("c")});
        QCOMPARE(reg.shortcut(QStringLiteral("c")), seqNew);

        // Case 4: unbind last remaining entry while dirty.
        backend.updatedIds.clear();
        reg.rebind(QStringLiteral("c"), seqA);
        reg.unbind(QStringLiteral("c"));
        reg.flush();
        QVERIFY(backend.updatedIds.isEmpty());
        QVERIFY(reg.bindings().isEmpty());
    }

    void readySlotMutatingRegistryQueuesNextFlush()
    {
        RecordingBackend backend;
        Registry reg(&backend);
        bool triggeredOnce = false;

        connect(&reg, &Registry::ready, this, [&]() {
            if (!triggeredOnce) {
                triggeredOnce = true;
                reg.bind(QStringLiteral("late"), QKeySequence(QStringLiteral("Meta+L")), QStringLiteral("Late"));
            }
        });

        reg.bind(QStringLiteral("first"), QKeySequence(QStringLiteral("Meta+F")), QStringLiteral("First"));
        reg.flush();
        QCOMPARE(backend.registeredIds, QStringList{QStringLiteral("first")});

        // The entry bound inside ready() must be dirty and reach the backend on
        // the next flush().
        backend.registeredIds.clear();
        reg.flush();
        QCOMPARE(backend.registeredIds, QStringList{QStringLiteral("late")});
    }

    void bindingsCacheInvalidatesAcrossMutations()
    {
        RecordingBackend backend;
        Registry reg(&backend);
        reg.bind(QStringLiteral("z"), QKeySequence(QStringLiteral("Meta+Z")), QStringLiteral("Z"), {}, true);
        reg.bind(QStringLiteral("a"), QKeySequence(QStringLiteral("Meta+A")), QStringLiteral("A"), {}, false);

        const auto all1 = reg.bindings(false);
        QCOMPARE(all1.size(), qsizetype(2));
        QCOMPARE(all1.at(0).id, QStringLiteral("a"));
        QCOMPARE(all1.at(1).id, QStringLiteral("z"));

        const auto pers1 = reg.bindings(true);
        QCOMPARE(pers1.size(), qsizetype(1));
        QCOMPARE(pers1.at(0).id, QStringLiteral("z"));

        // Rebind updates currentSeq and invalidates both caches.
        reg.rebind(QStringLiteral("z"), QKeySequence(QStringLiteral("Meta+Shift+Z")));
        QCOMPARE(reg.bindings(true).at(0).currentSeq, QKeySequence(QStringLiteral("Meta+Shift+Z")));
        QCOMPARE(reg.bindings(false).at(1).currentSeq, QKeySequence(QStringLiteral("Meta+Shift+Z")));

        // Flipping persistent flag invalidates persistent cache.
        reg.bind(QStringLiteral("a"), QKeySequence(QStringLiteral("Meta+A")), QStringLiteral("A"), {}, true);
        QCOMPARE(reg.bindings(true).size(), qsizetype(2));

        // Unbind invalidates both caches.
        reg.unbind(QStringLiteral("z"));
        QCOMPARE(reg.bindings(false).size(), qsizetype(1));
        QCOMPARE(reg.bindings(true).size(), qsizetype(1));
    }

    void callbackReentrancySelfUnbindAndBulkBind()
    {
        RecordingBackend backend;
        Registry reg(&backend);
        QSignalSpy triggeredSpy(&reg, &Registry::triggered);

        bool ran = false;
        reg.bind(QStringLiteral("self"), QKeySequence(QStringLiteral("Escape")), QStringLiteral("Self"), [&]() {
            ran = true;
            reg.unbind(QStringLiteral("self"));
            for (int i = 0; i < 8; ++i) {
                reg.bind(QStringLiteral("nav-%1").arg(i), QKeySequence(Qt::Key_1 + i), QStringLiteral("Nav"));
            }
        });
        reg.flush();

        backend.activate(QStringLiteral("self"));
        QVERIFY(ran);
        QCOMPARE(triggeredSpy.count(), 1);
        QCOMPARE(reg.bindings().size(), qsizetype(8));
    }

    void rebindEmptyUpdatesStateBeforeUnregister()
    {
        RecordingBackend backend;
        Registry reg(&backend);
        const QString id = QStringLiteral("act");
        reg.bind(id, QKeySequence(QStringLiteral("Meta+A")), QStringLiteral("Act"));
        reg.flush();
        QCOMPARE(reg.bindings().size(), qsizetype(1));

        bool observedStillActive = false;
        bool observedEffectiveEmpty = false;
        QKeySequence observedSeq(QStringLiteral("Meta+X"));
        QKeySequence observedCachedSeq(QStringLiteral("Meta+X"));
        backend.onUnregister = [&](const QString&) {
            observedStillActive = reg.isActive(id);
            observedEffectiveEmpty = reg.effectiveTriggers(id).isEmpty();
            observedSeq = reg.shortcut(id);
            observedCachedSeq = reg.bindings().at(0).currentSeq;
            // Re-entrantly grow m_bindings and m_sync to exercise reallocation
            // while unregisterShortcut() is on the stack.
            for (int i = 0; i < 16; ++i) {
                reg.bind(QStringLiteral("extra-%1").arg(i), QKeySequence(Qt::META | (Qt::Key_A + i)),
                         QStringLiteral("Extra"));
            }
        };

        reg.rebind(id, QKeySequence{});
        QCOMPARE(backend.unregisteredIds, QStringList{id});
        QVERIFY(observedStillActive);
        QVERIFY(observedEffectiveEmpty);
        QVERIFY(observedSeq.isEmpty());
        QVERIFY(observedCachedSeq.isEmpty());
        QCOMPARE(reg.bindings().size(), qsizetype(17));
        QVERIFY(reg.shortcut(id).isEmpty());
    }

    void callbackDestructorReentrancyOnBindAndUnbind()
    {
        RecordingBackend backend;
        Registry reg(&backend);

        int replaceDtorHits = 0;
        int unbindDtorHits = 0;
        bool replaceSawUpdatedBinding = false;
        bool unbindSawSwappedTail = false;

        auto makeGuard = [](std::function<void()> onDestroy) {
            return std::shared_ptr<void>(nullptr, [fn = std::move(onDestroy)](void*) {
                fn();
            });
        };

        const QString id = QStringLiteral("guarded");
        const QString tailId = QStringLiteral("tail");
        const QKeySequence seq1(QStringLiteral("Meta+1"));
        const QKeySequence seq2(QStringLiteral("Meta+2"));
        const QKeySequence tailSeq(QStringLiteral("Meta+3"));

        {
            auto guard = makeGuard([&]() {
                ++replaceDtorHits;
                const auto list = reg.bindings();
                replaceSawUpdatedBinding = (list.size() == 1) && (list.at(0).defaultSeq == seq2)
                    && (list.at(0).currentSeq == seq1) && (list.at(0).description == QStringLiteral("Two"))
                    && (reg.shortcut(id) == seq1);
            });
            reg.bind(id, seq1, QStringLiteral("One"), [g = std::move(guard)]() { });
        }
        reg.flush();
        // Warm the bindings cache before the replacement so the destructor
        // verifies cache invalidation occurred first.
        QCOMPARE(reg.bindings().size(), qsizetype(1));

        // Replacing via bind() destroys the old callback after state updates finish.
        {
            auto guard = makeGuard([&]() {
                ++unbindDtorHits;
                const auto list = reg.bindings();
                unbindSawSwappedTail = !reg.isActive(id) && (list.size() == 1) && (list.at(0).id == tailId)
                    && (reg.shortcut(tailId) == tailSeq);
            });
            reg.bind(id, seq2, QStringLiteral("Two"), [g = std::move(guard)]() { });
        }
        QCOMPARE(replaceDtorHits, 1);
        QVERIFY(replaceSawUpdatedBinding);

        // Bind a second entry and warm the cache so unbind(id) takes the
        // idx != last swap-and-pop path and invalidates a live cache.
        reg.bind(tailId, tailSeq, QStringLiteral("Tail"));
        QCOMPARE(reg.bindings().size(), qsizetype(2));

        // Removing via unbind() destroys the removed callback after swap-and-pop finishes.
        reg.unbind(id);
        QCOMPARE(unbindDtorHits, 1);
        QVERIFY(unbindSawSwappedTail);
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_SHORTCUTS_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        RecordingBackend backend;
        backend.recordIds = false;

        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and Qt/C malloc inside libPhosphorShortcuts.so are intercepted.
        {
            ScopedAllocCounter probeNew;
            Registry tempReg(&backend);
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorShortcuts.so");
            QVERIFY(tempReg.bindings().isEmpty());
        }
        {
            Registry tempReg(&backend);
            const QString id = QStringLiteral("probe-id");
            const QKeySequence seq(QStringLiteral("Meta+P"));
            const QString desc = QStringLiteral("Probe");
            ScopedAllocCounter probeMalloc;
            tempReg.bind(id, seq, desc);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorShortcuts.so");
            QCOMPARE(tempReg.shortcut(id), seq);
        }

        Registry reg(&backend);
        qint64 callbackHits = 0;
        QStringList ids;
        for (int i = 0; i < 32; ++i) {
            const QString id = QStringLiteral("act-%1").arg(i, 2, 10, QLatin1Char('0'));
            ids.append(id);
            reg.bind(
                id, QKeySequence(Qt::META | (Qt::Key_A + (i % 26))), QStringLiteral("Desc"),
                [&callbackHits]() {
                    ++callbackHits;
                },
                (i % 2) == 0);
        }
        reg.flush();

        const QString targetId = ids.at(15);
        const QString missId = QStringLiteral("missing");
        const QKeySequence seqA(QStringLiteral("Meta+Shift+A"));
        const QKeySequence seqB(QStringLiteral("Meta+Shift+B"));

        // Warm caches and QObject weak-reference control block once before
        // measuring steady-state allocations.
        QCOMPARE(reg.bindings(false).size(), qsizetype(32));
        QCOMPARE(reg.bindings(true).size(), qsizetype(16));
        backend.activate(targetId);
        QCOMPARE(callbackHits, qint64(1));

        // 1. No-op flush(), cached bindings(), shortcut(), isActive(), activate()
        {
            qint64 sink = 0;
            const int flushesBefore = backend.flushCount;
            const qint64 hitsBefore = callbackHits;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                reg.flush();
                sink += reg.bindings(false).size();
                sink += reg.bindings(true).size();
                sink += reg.shortcut(targetId).count();
                sink += reg.isActive(targetId) ? 1 : 0;
                sink += reg.isActive(missId) ? 1 : 0;
                backend.activate(targetId);
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(backend.flushCount - flushesBefore, 64);
            QCOMPARE(callbackHits - hitsBefore, qint64(64));
            QCOMPARE(sink, qint64(64) * (32 + 16 + 1 + 1));
        }

        // 2. Single rebind() + flush() steady state (reuses m_dirtyIndices capacity)
        {
            const int updatesBefore = backend.updateCount;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                reg.rebind(targetId, (i % 2 == 0) ? seqA : seqB);
                reg.flush();
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(backend.updateCount - updatesBefore, 64);
        }
#endif
    }
};

QTEST_MAIN(TestShortcutsDoD)
#include "test_shortcuts_dod.moc"
