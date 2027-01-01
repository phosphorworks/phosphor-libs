// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ExtensionSlotModel.h"
#include "PhosphorControl/ModuleMetadata.h"
#include "PhosphorControl/PageController.h"
#include "PhosphorControl/PageRegistry.h"
#include "PhosphorControl/SearchEntry.h"
#include "PhosphorControl/SearchRanker.h"
#include "PhosphorControl/SidebarRows.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QLocale>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#if defined(__linux__) && !defined(Q_MOC_RUN) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)       \
    && !defined(__SANITIZE_MEMORY__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)          \
    && !__has_feature(leak_sanitizer)
#define PHOSPHOR_CONTROL_ALLOC_INTERPOSE 1
#endif
#else
#define PHOSPHOR_CONTROL_ALLOC_INTERPOSE 1
#endif
#endif

#if defined(PHOSPHOR_CONTROL_ALLOC_INTERPOSE)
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

#endif // PHOSPHOR_CONTROL_ALLOC_INTERPOSE

using namespace PhosphorControl;

namespace {

class StubPageController : public PageController
{
    Q_OBJECT
public:
    explicit StubPageController(QString id, QObject* parent = nullptr)
        : PageController(std::move(id), parent)
    {
    }
    bool isDirty() const override
    {
        return false;
    }
    void apply() override
    {
    }
    void discard() override
    {
    }
};

} // namespace

class TestPhosphorControlDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void foldForSearchEdgeCases()
    {
        QCOMPARE(SearchRanker::foldForSearch(QString()), QString());
        QCOMPARE(SearchRanker::foldForSearch(QStringLiteral("window gaps 123")), QStringLiteral("window gaps 123"));
        QCOMPARE(SearchRanker::foldForSearch(QStringLiteral("Window GAPS & Borders")),
                 QStringLiteral("window gaps & borders"));
        QCOMPARE(SearchRanker::foldForSearch(QStringLiteral("Caf\u00e9 Na\u00efve R\u00e9sum\u00e9")),
                 QStringLiteral("cafe naive resume"));
        QCOMPARE(SearchRanker::foldForSearch(QStringLiteral("Stra\u00dfe")), QStringLiteral("strasse"));
        QCOMPARE(SearchRanker::foldForSearch(QStringLiteral("GR\u00d6\u1e9eE")), QStringLiteral("grosse"));
    }

    void editDistanceStackAndHeapSpill()
    {
        QCOMPARE(SearchRanker::editDistance(QString(), QStringLiteral("abc")), 3);
        QCOMPARE(SearchRanker::editDistance(QStringLiteral("abc"), QString()), 3);
        QCOMPARE(SearchRanker::editDistance(QStringLiteral("kitten"), QStringLiteral("sitting")), 3);
        QCOMPARE(SearchRanker::editDistance(QStringLiteral("sitting"), QStringLiteral("kitten")), 3);

        // Exact 127-char stack boundary.
        const QString a127(127, QLatin1Char('a'));
        QString b127 = a127;
        b127[0] = QLatin1Char('b');
        b127[63] = QLatin1Char('c');
        b127[126] = QLatin1Char('d');
        QCOMPARE(SearchRanker::editDistance(a127, b127), 3);

        // Past 127-char stack limit: spills to heap.
        const QString a200(200, QLatin1Char('x'));
        QString b200 = a200;
        b200[10] = QLatin1Char('y');
        b200[199] = QLatin1Char('z');
        QCOMPARE(SearchRanker::editDistance(a200, b200), 2);
        QCOMPARE(SearchRanker::editDistance(b200, a200), 2);
    }

    void rankPartialSortAndHeapSpill()
    {
        QVector<SearchEntry> catalog;
        catalog.reserve(100);
        for (int i = 0; i < 100; ++i) {
            SearchEntry e;
            e.pageId = QStringLiteral("page_%1").arg(i);
            if (i == 50) {
                e.title = QStringLiteral("alpha");
            } else if (i % 2 == 0) {
                e.title = QStringLiteral("alpha option %1").arg(i);
            } else {
                e.title = QStringLiteral("group alpha %1").arg(i);
            }
            SearchRanker::prefold(e);
            catalog.push_back(std::move(e));
        }

        // Empty query and zero limit return empty results.
        QVERIFY(SearchRanker::rank(QStringLiteral("   "), catalog, 10).isEmpty());
        QVERIFY(SearchRanker::rank(QStringLiteral("alpha"), catalog, 0).isEmpty());

        // Spills past the 64-entry stack buffer and preserves exact tie order.
        const QVector<SearchEntry> all = SearchRanker::rank(QStringLiteral("alpha"), catalog, -1);
        QCOMPARE(all.size(), 100);
        QCOMPARE(all.at(0).pageId, QStringLiteral("page_50"));

        const QVector<SearchEntry> top10 = SearchRanker::rank(QStringLiteral("alpha"), catalog, 10);
        QCOMPARE(top10.size(), 10);
        for (int i = 0; i < 10; ++i) {
            QCOMPARE(top10.at(i).pageId, all.at(i).pageId);
        }
    }

    void closestTitleEarlyExitAndTieOrder()
    {
        QVector<SearchEntry> catalog;
        for (const QString& title :
             {QStringLiteral("General"), QStringLiteral("Window Gaps"), QStringLiteral("Window Maps"),
              QStringLiteral("Very Long Unrelated Settings Page")}) {
            SearchEntry e;
            e.title = title;
            SearchRanker::prefold(e);
            catalog.push_back(std::move(e));
        }

        // Exact match returns immediately.
        QCOMPARE(SearchRanker::closestTitle(QStringLiteral("window gaps"), catalog, 3), QStringLiteral("Window Gaps"));
        // Tie at distance 1 keeps the first matching entry.
        QCOMPARE(SearchRanker::closestTitle(QStringLiteral("window zaps"), catalog, 3), QStringLiteral("Window Gaps"));
        // Length difference larger than tolerance skips long entries.
        QCOMPARE(SearchRanker::closestTitle(QStringLiteral("xyz"), catalog, 1), QString());

        // Non-prefolded entries still match identically.
        QVector<SearchEntry> unprefolded;
        SearchEntry raw;
        raw.title = QStringLiteral("GR\u00d6\u1e9eE");
        unprefolded.push_back(raw);
        QCOMPARE(SearchRanker::closestTitle(QStringLiteral("grosxe"), unprefolded, 1),
                 QStringLiteral("GR\u00d6\u1e9eE"));
    }

    void moduleMetadataScannersAndSlotVersion()
    {
        // Rejects trailing newline in Id, empty segment in Page Id, invalid category,
        // invalid anchor, bad locale suffixes, and unfit characters.
        const QJsonObject bad{
            {QStringLiteral("Id"), QStringLiteral("mod\n")},
            {QStringLiteral("ApiVersion"), 1},
            {QStringLiteral("Name"), QStringLiteral("Bad\x01Name")},
            {QStringLiteral("Name[pt-BR]"), QStringLiteral("Wrong dash")},
            {QStringLiteral("Name[]"), QStringLiteral("Empty locale")},
            {QStringLiteral("Name[_de]"), QStringLiteral("Leading underscore")},
            {QStringLiteral("Name[de_]"), QStringLiteral("Trailing underscore")},
            {QStringLiteral("Name[de__DE]"), QStringLiteral("Double underscore")},
            {QStringLiteral("Category"), QStringLiteral("Bad_Cat")},
            {QStringLiteral("Pages"),
             QJsonArray{
                 QJsonObject{
                     {QStringLiteral("Id"), QStringLiteral("a//b")},
                     {QStringLiteral("Name"), QStringLiteral("Double slash")},
                 },
                 QJsonObject{
                     {QStringLiteral("Id"), QStringLiteral("a/")},
                     {QStringLiteral("Name"), QStringLiteral("Trailing slash")},
                 },
                 QJsonObject{
                     {QStringLiteral("Id"), QStringLiteral("good")},
                     {QStringLiteral("Name"), QStringLiteral("Good")},
                     {QStringLiteral("Anchors"), QJsonArray{QStringLiteral(".leadingdot")}},
                 },
             }},
        };
        QStringList errors;
        QStringList warnings;
        ModuleMetadata::parse(bad, QLocale::c(), &errors, &warnings);
        QCOMPARE(errors.size(), 6);
        const QString joinedErrors = errors.join(QLatin1Char('\n'));
        QVERIFY2(joinedErrors.contains(QStringLiteral("\"Id\" must match")), qPrintable(joinedErrors));
        QVERIFY2(joinedErrors.contains(QStringLiteral("\"Name\" holds a character")), qPrintable(joinedErrors));
        QVERIFY2(joinedErrors.contains(QStringLiteral("\"Category\" Bad_Cat")), qPrintable(joinedErrors));
        QVERIFY2(joinedErrors.contains(QStringLiteral("page id a//b")), qPrintable(joinedErrors));
        QVERIFY2(joinedErrors.contains(QStringLiteral("page id a/")), qPrintable(joinedErrors));
        QVERIFY2(joinedErrors.contains(QStringLiteral("anchor .leadingdot")), qPrintable(joinedErrors));
        QCOMPARE(warnings.size(), 5);

        // Accepts valid multi-part locale and a long locale suffix without
        // warnings (exercising isValidLocaleSuffix), and verifies slotVersion()
        // before:/after: matching.
        const QString longLocale = QStringLiteral("zh_") + QString(70, QLatin1Char('A'));
        const QJsonObject good{
            {QStringLiteral("Id"), QStringLiteral("valid.mod_1-test")},
            {QStringLiteral("ApiVersion"), 1},
            {QStringLiteral("Name"), QStringLiteral("Valid\tName\nLine2")},
            {QStringLiteral("Name[zh_Hant_TW]"), QStringLiteral("Traditional")},
            {QStringLiteral("Name[") + longLocale + QLatin1Char(']'), QStringLiteral("LongLocale")},
            {QStringLiteral("Category"), QStringLiteral("cat-1")},
            {QStringLiteral("Pages"),
             QJsonArray{
                 QJsonObject{
                     {QStringLiteral("Id"), QStringLiteral("sec/sub_1.a-b")},
                     {QStringLiteral("Name"), QStringLiteral("Sub")},
                     {QStringLiteral("Anchors"), QJsonArray{QStringLiteral("speed"), QStringLiteral("accel")}},
                 },
             }},
            {QStringLiteral("ExtensionPoints"),
             QJsonArray{
                 QJsonObject{
                     {QStringLiteral("Page"), QStringLiteral("sec/sub_1.a-b")},
                     {QStringLiteral("Id"), QStringLiteral("anchors")},
                     {QStringLiteral("Version"), 3},
                 },
             }},
        };
        errors.clear();
        warnings.clear();
        const ModuleMetadata parsed =
            ModuleMetadata::parse(good, QLocale(QStringLiteral("zh_Hant_TW")), &errors, &warnings);
        QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("; "))));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QStringLiteral("; "))));
        QCOMPARE(parsed.name, QStringLiteral("Traditional"));
        QCOMPARE(parsed.slotVersion(QStringLiteral("sec/sub_1.a-b"), QStringLiteral("before:speed")), 3);
        QCOMPARE(parsed.slotVersion(QStringLiteral("sec/sub_1.a-b"), QStringLiteral("after:accel")), 3);
        QCOMPARE(parsed.slotVersion(QStringLiteral("sec/sub_1.a-b"), QStringLiteral("before:missing")), 0);
        QCOMPARE(parsed.slotVersion(QStringLiteral("sec/sub_1.a-b"), QStringLiteral("before:speed:extra")), 0);
    }

    void pageRegistryTreeOrderSpillAndSidebarProbe()
    {
        PageRegistry registry;
        std::vector<std::unique_ptr<StubPageController>> controllers;
        controllers.reserve(80);

        // Register 75 top-level pages so pagesInTreeOrder() spills its 64-entry stack buffer.
        for (int i = 0; i < 75; ++i) {
            const QString id = QStringLiteral("root_%1").arg(i);
            controllers.push_back(std::make_unique<StubPageController>(id));
            PageRegistry::Entry entry;
            entry.id = id;
            entry.title = QStringLiteral("Root %1").arg(i);
            entry.qmlSource = QUrl(QStringLiteral("qrc:/root.qml"));
            entry.controller = controllers.back().get();
            QVERIFY(registry.registerPage(std::move(entry)));
        }

        // Add a drill parent with 1 navigable child (flattens) and one with 2 (stays drill).
        controllers.push_back(std::make_unique<StubPageController>(QStringLiteral("drill_one")));
        PageRegistry::Entry drillOne;
        drillOne.id = QStringLiteral("drill_one");
        drillOne.title = QStringLiteral("Drill One");
        drillOne.controller = controllers.back().get();
        QVERIFY(registry.registerPage(std::move(drillOne)));

        controllers.push_back(std::make_unique<StubPageController>(QStringLiteral("drill_one/leaf")));
        PageRegistry::Entry leafOne;
        leafOne.id = QStringLiteral("drill_one/leaf");
        leafOne.parentId = QStringLiteral("drill_one");
        leafOne.title = QStringLiteral("Leaf One");
        leafOne.qmlSource = QUrl(QStringLiteral("qrc:/leaf.qml"));
        leafOne.controller = controllers.back().get();
        QVERIFY(registry.registerPage(std::move(leafOne)));

        controllers.push_back(std::make_unique<StubPageController>(QStringLiteral("drill_two")));
        PageRegistry::Entry drillTwo;
        drillTwo.id = QStringLiteral("drill_two");
        drillTwo.title = QStringLiteral("Drill Two");
        drillTwo.controller = controllers.back().get();
        QVERIFY(registry.registerPage(std::move(drillTwo)));

        for (int j = 0; j < 2; ++j) {
            const QString id = QStringLiteral("drill_two/leaf_%1").arg(j);
            controllers.push_back(std::make_unique<StubPageController>(id));
            PageRegistry::Entry leaf;
            leaf.id = id;
            leaf.parentId = QStringLiteral("drill_two");
            leaf.title = QStringLiteral("Leaf %1").arg(j);
            leaf.qmlSource = QUrl(QStringLiteral("qrc:/leaf.qml"));
            leaf.controller = controllers.back().get();
            QVERIFY(registry.registerPage(std::move(leaf)));
        }

        const QList<const PageRegistry::Entry*> ordered = registry.pagesInTreeOrder();
        QCOMPARE(ordered.size(), 80);
        QCOMPARE(ordered.at(0)->id, QStringLiteral("root_0"));
        QCOMPARE(ordered.at(74)->id, QStringLiteral("root_74"));

        const QVariantMap data = registry.pageData(QStringLiteral("root_0"));
        QCOMPARE(data.value(QStringLiteral("id")).toString(), QStringLiteral("root_0"));
        QCOMPARE(data.value(QStringLiteral("title")).toString(), QStringLiteral("Root 0"));

        SidebarRows sidebar;
        sidebar.setRegistry(&registry);
        QCOMPARE(sidebar.resolveDrillScope(QStringLiteral("drill_one")), QString());
        QCOMPARE(sidebar.resolveDrillScope(QStringLiteral("drill_two")), QStringLiteral("drill_two"));
    }

    void extensionSlotModelRoleNamesCached()
    {
        ExtensionSlotModel model;
        const QHash<int, QByteArray> first = model.roleNames();
        const QHash<int, QByteArray> second = model.roleNames();
        QCOMPARE(first.size(), 14);
        QCOMPARE(first, second);
        QCOMPARE(first.value(ExtensionSlotModel::ExtensionIdRole), QByteArrayLiteral("extensionId"));
        QCOMPARE(first.value(ExtensionSlotModel::ErrorRole), QByteArrayLiteral("error"));
        QCOMPARE(first.value(ExtensionSlotModel::IconRole), QByteArrayLiteral("iconName"));
        QCOMPARE(first.value(ExtensionSlotModel::OrderRole), QByteArrayLiteral("order"));
        QCOMPARE(first.value(ExtensionSlotModel::ModulePageActionRole), QByteArrayLiteral("modulePageAction"));
    }

    void hotPathsZeroHeapAllocations()
    {
#if defined(PHOSPHOR_CONTROL_ALLOC_INTERPOSE)
        // Positive control 1: malloc inside libPhosphorControl.so (QString allocation).
        {
            std::size_t mallocCount = 0;
            QString folded;
            {
                ScopedAllocCounter counter;
                folded = SearchRanker::foldForSearch(QStringLiteral("UPPERCASE ALLOCATION PROBE STRING"));
                mallocCount = counter.mallocAllocs();
            }
            QCOMPARE(folded.size(), 33);
            QVERIFY2(mallocCount > 0, "Expected cross-DSO malloc inside libPhosphorControl.so to be observed");
        }

        // Positive control 2: operator new inside libPhosphorControl.so / libQt6Core.so
        // (stack-constructed SidebarRows performs zero test-local heap allocations while
        // QObjectPrivate is allocated via cross-DSO operator new).
        {
            std::size_t newCount = 0;
            {
                ScopedAllocCounter counter;
                SidebarRows sidebar;
                newCount = counter.newAllocs();
                Q_UNUSED(sidebar);
            }
            QVERIFY2(newCount > 0, "Expected cross-DSO operator new inside libPhosphorControl.so to be observed");
        }

        // Prepare steady-state fixtures before measurement.
        const QString lowerAscii = QStringLiteral("window gaps and borders");
        const QString foldedA = QStringLiteral("window gaps and borders");
        const QString foldedB = QStringLiteral("windw gps and boredrs");

        QVector<SearchEntry> catalog;
        catalog.reserve(16);
        for (int i = 0; i < 16; ++i) {
            SearchEntry e;
            e.pageId = QStringLiteral("page_%1").arg(i);
            e.title = (i == 7) ? QStringLiteral("Window Gaps & Borders") : QStringLiteral("Display Option %1").arg(i);
            e.subtitle = QStringLiteral("Appearance > Group");
            e.keywords = {QStringLiteral("spacing"), QStringLiteral("margin")};
            SearchRanker::prefold(e);
            catalog.push_back(std::move(e));
        }

        const QJsonObject metaJson{
            {QStringLiteral("Id"), QStringLiteral("zeroalloc.mod")},
            {QStringLiteral("ApiVersion"), 1},
            {QStringLiteral("Name"), QStringLiteral("Zero Alloc")},
            {QStringLiteral("Pages"),
             QJsonArray {
                 QJsonObject{
                     {QStringLiteral("Id"), QStringLiteral("main")},
                     {QStringLiteral("Name"), QStringLiteral("Main")},
                     {QStringLiteral("Anchors"),
                      QJsonArray {
                          QStringLiteral("speed"),
                          QStringLiteral("accel")
                      }},
                 },
             }},
        };
        QStringList metaErrors;
        const ModuleMetadata meta = ModuleMetadata::parse(metaJson, QLocale::c(), &metaErrors);
        QVERIFY(metaErrors.isEmpty());
        const QString pageId = QStringLiteral("main");
        const QString slotBefore = QStringLiteral("before:speed");
        const QString slotAfter = QStringLiteral("after:accel");
        const QString queryLower = QStringLiteral("window gaps");
        const QString typoLower = QStringLiteral("windw gaps & borders");

        ExtensionSlotModel slotModel;
        // Warm up function-local static roleNames cache before measuring.
        QCOMPARE(slotModel.roleNames().size(), 14);

        std::size_t totalAllocs = 0;
        bool allChecksPassed = true;
        {
            ScopedAllocCounter counter;
            for (int iter = 0; iter < 32; ++iter) {
                const QString f = SearchRanker::foldForSearch(lowerAscii);
                allChecksPassed = allChecksPassed && (f.size() == lowerAscii.size());

                const int d = SearchRanker::editDistance(foldedA, foldedB);
                allChecksPassed = allChecksPassed && (d == 4);

                const int s = SearchRanker::score(queryLower, catalog.at(7));
                allChecksPassed = allChecksPassed && (s == 800);

                const QString closest = SearchRanker::closestTitle(typoLower, catalog, 2);
                allChecksPassed = allChecksPassed && (closest == QStringLiteral("Window Gaps & Borders"));

                allChecksPassed = allChecksPassed && (meta.slotVersion(pageId, slotBefore) == 1);
                allChecksPassed = allChecksPassed && (meta.slotVersion(pageId, slotAfter) == 1);

                const QHash<int, QByteArray> roles = slotModel.roleNames();
                allChecksPassed = allChecksPassed && (roles.size() == 14);
            }
            totalAllocs = counter.totalAllocs();
        }
        QVERIFY(allChecksPassed);
        QCOMPARE(totalAllocs, std::size_t{0});
#else
        QSKIP("Allocator interposition is disabled under sanitizers or non-Linux targets");
#endif
    }
};

QTEST_GUILESS_MAIN(TestPhosphorControlDod)

#include "test_control_dod.moc"
