// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/DirectoryLoader.h>
#include <PhosphorFsLoader/IDirectoryLoaderSink.h>
#include <PhosphorFsLoader/MetadataPackScanStrategy.h>
#include <PhosphorFsLoader/PackPathGuard.h>
#include <PhosphorFsLoader/SchemaValidator.h>
#include <PhosphorFsLoader/WatchedDirectorySet.h>
#include <PhosphorFsLoader/WatchedFileSet.h>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <optional>

using namespace PhosphorFsLoader;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_FSLOADER_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_FSLOADER_HAS_SANITIZER 1
#else
#define PHOSPHOR_FSLOADER_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_FSLOADER_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHOR_FSLOADER_HAS_SANITIZER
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
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    if (t_resolving) {
        return bootstrapAlloc(size);
    }
    ensureRealAllocators();
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realMalloc(size);
}

__attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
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
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realCalloc(nmemb, size);
}

__attribute__((visibility("default"))) void* realloc(void* ptr, std::size_t size) noexcept
{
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
    if (t_resolving) {
        return;
    }
    ensureRealAllocators();
    g_realFree(ptr);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (t_resolving) {
        void* p = bootstrapAlloc(size);
        if (!p) {
            std::abort();
        }
        return p;
    }
    ensureRealAllocators();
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
    if (t_resolving) {
        return bootstrapAlloc(size);
    }
    ensureRealAllocators();
    if (t_countAllocs) {
        ++t_newCount;
    }
    return g_realMalloc(size == 0 ? 1 : size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    const std::size_t alignment = static_cast<std::size_t>(align);
    if (t_resolving) {
        void* p = bootstrapAllocAligned(size, alignment);
        if (!p) {
            std::abort();
        }
        return p;
    }
    ensureRealAllocators();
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
    if (t_resolving) {
        return bootstrapAllocAligned(size, alignment);
    }
    ensureRealAllocators();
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
    if (!ptr || isBootstrapPtr(ptr) || t_resolving) {
        return;
    }
    ensureRealAllocators();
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

#endif // !defined(Q_MOC_RUN) && !PHOSPHOR_FSLOADER_HAS_SANITIZER

struct DoDPackPayload
{
    QString id;
    QString title;
    bool isUser = false;
};

class DoDDirSink final : public IDirectoryLoaderSink
{
public:
    std::optional<ParsedEntry> parseFile(const QString& filePath) override
    {
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::nullopt;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        if (!doc.isObject()) {
            return std::nullopt;
        }
        const QJsonObject obj = doc.object();
        ParsedEntry entry;
        entry.key = obj.value(QLatin1StringView("name")).toString();
        entry.sourcePath = filePath;
        entry.payload = obj.value(QLatin1StringView("value")).toInt();
        return entry;
    }

    void commitBatch(const QStringList& removed, const QList<ParsedEntry>& entries) override
    {
        lastRemoved = removed;
        lastEntries = entries;
    }

    QStringList lastRemoved;
    QList<ParsedEntry> lastEntries;
};

class TestFsLoaderDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphorfsloader.*.debug=false\n"
                           "phosphorfsloader.*.info=false"));
    }

    void schemaValidatorOutOfOrderNonBmpAndPuaLargeObject()
    {
        // Build a >64-member object mixing non-BMP keys (U+1F600+, UTF-16
        // surrogates 0xD83D) and PUA keys (U+E000+, UTF-16 0xE000). Qt orders
        // 0xD83D before 0xE000, while UTF-8 orders 0xEE before 0xF0. This
        // exercises the large-object out-of-order spill and sort path.
        QJsonObject properties;
        QJsonObject doc;
        for (int i = 0; i < 40; ++i) {
            const QString nonBmpKey = QString::fromUcs4(U"\U0001F600") + QString::number(i);
            const QString puaKey = QString(QChar(0xE000 + i));
            properties.insert(nonBmpKey, QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
            properties.insert(puaKey, QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
            doc.insert(nonBmpKey, i);
            doc.insert(puaKey, QStringLiteral("val-%1").arg(i));
        }
        QJsonObject schemaObj;
        schemaObj.insert(QStringLiteral("$schema"), QStringLiteral("https://json-schema.org/draft/2020-12/schema"));
        schemaObj.insert(QStringLiteral("type"), QStringLiteral("object"));
        schemaObj.insert(QStringLiteral("properties"), properties);
        schemaObj.insert(QStringLiteral("additionalProperties"), false);

        const SchemaValidator validator(QJsonDocument(schemaObj).toJson(QJsonDocument::Compact));
        QVERIFY(validator.isValid());
        QVERIFY(!validator.validate(doc).has_value());

        // Break one PUA key's type and verify the validator reports the exact key.
        const QString brokenPuaKey = QString(QChar(0xE000 + 15));
        doc.insert(brokenPuaKey, 999);
        const auto errors = validator.validate(doc);
        QVERIFY(errors.has_value());
        QCOMPARE(errors->size(), qsizetype(1));
        QCOMPARE(errors->at(0).path, QLatin1Char('/') + brokenPuaKey);
    }

    void schemaValidatorNulVsSurrogateErrorPrecedenceAndHeapSpill()
    {
        const SchemaValidator validator(
            QByteArrayLiteral("{\"$schema\":\"https://json-schema.org/draft/2020-12/schema\",\"type\":\"object\"}"));
        QVERIFY(validator.isValid());

        // Unpaired surrogate before U+0000 must still report U+0000 first.
        QString bothBad;
        bothBad.append(QChar(0xD800));
        bothBad.append(QStringLiteral("middle"));
        bothBad.append(QChar(0x0000));
        QJsonObject obj;
        obj.insert(QStringLiteral("v"), bothBad);
        const auto errors = validator.validate(obj);
        QVERIFY(errors.has_value());
        QCOMPARE(errors->size(), qsizetype(1));
        QVERIFY(errors->at(0).message.contains(QStringLiteral("U+0000")));

        // Long valid string (> 256 bytes) exercises the heapBuf spill path.
        const QString longValid(400, QChar(u'a'));
        QJsonObject longObj;
        longObj.insert(QString(200, QChar(u'k')), longValid);
        QVERIFY(!validator.validate(longObj).has_value());
    }

    void directoryLoaderAndPackScanCachesUpdateAcrossScans()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString jsonDir = tempDir.filePath(QStringLiteral("json"));
        QVERIFY(QDir().mkpath(jsonDir));

        auto writeJson = [&](const QString& name, int val) -> bool {
            QFile f(jsonDir + QLatin1Char('/') + name + QStringLiteral(".json"));
            if (!f.open(QIODevice::WriteOnly)) {
                return false;
            }
            const QByteArray payload = QStringLiteral("{\"name\":\"%1\",\"value\":%2}").arg(name).arg(val).toUtf8();
            return f.write(payload) == payload.size();
        };
        QVERIFY(writeJson(QStringLiteral("zeta"), 1));
        QVERIFY(writeJson(QStringLiteral("alpha"), 2));

        DoDDirSink sink;
        DirectoryLoader loader(sink);
        QCOMPARE(loader.loadFromDirectory(jsonDir, LiveReload::Off), 2);
        QCOMPARE(loader.entries().size(), qsizetype(2));
        QCOMPARE(loader.entries().at(0).key, QStringLiteral("alpha"));
        QCOMPARE(loader.entries().at(1).key, QStringLiteral("zeta"));

        // Add one entry and remove one entry, then verify cache updates.
        QVERIFY(QFile::remove(jsonDir + QStringLiteral("/zeta.json")));
        QVERIFY(writeJson(QStringLiteral("mid"), 3));
        loader.rescanNow();
        QCOMPARE(loader.registeredCount(), 2);
        QCOMPARE(loader.entries().at(0).key, QStringLiteral("alpha"));
        QCOMPARE(loader.entries().at(1).key, QStringLiteral("mid"));
        QCOMPARE(sink.lastRemoved, QStringList{QStringLiteral("zeta")});

        // MetadataPackScanStrategy cache stays sorted across additions and removals.
        const QString packDir = tempDir.filePath(QStringLiteral("packs"));
        QVERIFY(QDir().mkpath(packDir + QStringLiteral("/p-b")));
        QVERIFY(QDir().mkpath(packDir + QStringLiteral("/p-a")));
        for (const QString& id : {QStringLiteral("p-b"), QStringLiteral("p-a")}) {
            QFile f(packDir + QLatin1Char('/') + id + QStringLiteral("/metadata.json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QStringLiteral("{\"id\":\"%1\",\"title\":\"%1\"}").arg(id).toUtf8());
        }

        MetadataPackScanStrategy<DoDPackPayload> strategy(
            [](const QString&, const QJsonObject& root, bool isUser) -> std::optional<DoDPackPayload> {
                return DoDPackPayload{root.value(QLatin1StringView("id")).toString(),
                                      root.value(QLatin1StringView("title")).toString(), isUser};
            },
            []() { });
        strategy.performScan({packDir});
        QCOMPARE(strategy.packIds(), (QStringList{QStringLiteral("p-a"), QStringLiteral("p-b")}));
        QCOMPARE(strategy.packs().size(), qsizetype(2));
        QCOMPARE(strategy.packs().at(0).id, QStringLiteral("p-a"));
        QCOMPARE(strategy.packs().at(1).id, QStringLiteral("p-b"));

        QVERIFY(QFile::remove(packDir + QStringLiteral("/p-a/metadata.json")));
        strategy.performScan({packDir});
        QCOMPARE(strategy.packIds(), QStringList{QStringLiteral("p-b")});
        QCOMPARE(strategy.packs().size(), qsizetype(1));
        QCOMPARE(strategy.packs().at(0).id, QStringLiteral("p-b"));
    }

    void watchedFileSetDenseFingerprintTracking()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString f1 = tempDir.filePath(QStringLiteral("a.txt"));
        const QString f2 = tempDir.filePath(QStringLiteral("b.txt"));
        for (const QString& p : {f1, f2}) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("init\n");
        }

        WatchedFileSet set;
        set.setDebounceInterval(20);
        // Duplicates and empty entries are dropped while order is preserved.
        set.setPaths({QString(), f1, f2, f1 + QStringLiteral("/../a.txt")});
        QCOMPARE(set.paths(), (QStringList{f1, f2}));

        // Mutate f2 before reordering and shrinking the watched set, then
        // verify the retained baseline carries over and triggers filesChanged.
        QSignalSpy spy(&set, &WatchedFileSet::filesChanged);
        {
            QFile f(f2);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("mutated before reorder\n");
        }
        set.setPaths({f2, f1});
        QCOMPARE(set.paths(), (QStringList{f2, f1}));
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 2000);
        QCOMPARE(spy.at(0).at(0).toStringList(), QStringList{f2});

        // Drop f1 while retaining f2 at index 0, then verify a later edit fires.
        spy.clear();
        set.setPaths({f2});
        QCOMPARE(set.paths(), QStringList{f2});
        {
            QFile f(f2);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("updated content longer after shrink\n");
        }
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 2000);
        QCOMPARE(spy.at(0).at(0).toStringList(), QStringList{f2});
    }

    void packPathGuardRefusesQrcPathsEvenWhenColonExistsInCwd()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString packDir = tempDir.path();
        QVERIFY(QDir(packDir).mkpath(QStringLiteral(":/shaders")));

        const QString savedCwd = QDir::currentPath();
        struct CwdRestorer
        {
            QString path;
            ~CwdRestorer()
            {
                QDir::setCurrent(path);
            }
        } restorer{savedCwd};
        QVERIFY(QDir::setCurrent(packDir));

        QVERIFY(!resolveWithinDirectory(QStringLiteral(":/shaders/foo.frag"), packDir, AbsolutePathPolicy::Reject)
                     .has_value());
    }

    void filterNewSearchPathsAboveAndBelowHashThreshold()
    {
        // Below hash threshold (<= 64).
        const QStringList smallAlready{QStringLiteral("/a"), QStringLiteral("/b")};
        const QStringList smallCands{QString(), QStringLiteral("/a/"), QStringLiteral("/c/"), QStringLiteral("/c")};
        QCOMPARE(WatchedDirectorySet::filterNewSearchPaths(smallCands, smallAlready),
                 QStringList{QStringLiteral("/c")});

        // Above hash threshold (> 64).
        QStringList bigAlready;
        QStringList bigCands;
        for (int i = 0; i < 40; ++i) {
            bigAlready.append(QStringLiteral("/opt/dir-%1").arg(i));
        }
        for (int i = 0; i < 80; ++i) {
            bigCands.append(QStringLiteral("/opt/dir-%1/").arg(i));
            bigCands.append(QStringLiteral("/opt/dir-%1").arg(i));
        }
        const QStringList filtered = WatchedDirectorySet::filterNewSearchPaths(bigCands, bigAlready);
        QCOMPARE(filtered.size(), qsizetype(40));
        QCOMPARE(filtered.first(), QStringLiteral("/opt/dir-40"));
        QCOMPARE(filtered.last(), QStringLiteral("/opt/dir-79"));
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_FSLOADER_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and Qt/C malloc inside libPhosphorFsLoader.so are intercepted.
        {
            const QByteArray tinySchema = QByteArrayLiteral("{\"type\":\"object\"}");
            ScopedAllocCounter probeNew;
            SchemaValidator tempValidator(tinySchema);
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorFsLoader.so");
            QVERIFY(tempValidator.isValid());
        }
        {
            const QStringList already{QStringLiteral("/opt/a")};
            const QStringList cands{QStringLiteral("/opt/b"), QStringLiteral("/opt/c")};
            ScopedAllocCounter probeMalloc;
            const QStringList out = WatchedDirectorySet::filterNewSearchPaths(cands, already);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorFsLoader.so");
            QCOMPARE(out.size(), qsizetype(2));
        }

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString jsonDir = tempDir.filePath(QStringLiteral("entries"));
        const QString packDir = tempDir.filePath(QStringLiteral("packs"));
        QVERIFY(QDir().mkpath(jsonDir));
        QVERIFY(QDir().mkpath(packDir));

        for (int i = 0; i < 32; ++i) {
            const QString name = QStringLiteral("item-%1").arg(i, 2, 10, QLatin1Char('0'));
            QFile jf(jsonDir + QLatin1Char('/') + name + QStringLiteral(".json"));
            QVERIFY(jf.open(QIODevice::WriteOnly));
            jf.write(QStringLiteral("{\"name\":\"%1\",\"value\":%2}").arg(name).arg(i).toUtf8());

            const QString pdir = packDir + QLatin1Char('/') + name;
            QVERIFY(QDir().mkpath(pdir));
            QFile pf(pdir + QStringLiteral("/metadata.json"));
            QVERIFY(pf.open(QIODevice::WriteOnly));
            pf.write(QStringLiteral("{\"id\":\"%1\",\"title\":\"%1\"}").arg(name).toUtf8());
        }

        DoDDirSink sink;
        DirectoryLoader loader(sink);
        QCOMPARE(loader.loadFromDirectory(jsonDir, LiveReload::Off), 32);

        MetadataPackScanStrategy<DoDPackPayload> strategy(
            [](const QString&, const QJsonObject& root, bool isUser) -> std::optional<DoDPackPayload> {
                return DoDPackPayload{root.value(QLatin1StringView("id")).toString(),
                                      root.value(QLatin1StringView("title")).toString(), isUser};
            },
            [](){});
        strategy.performScan({packDir});
        QCOMPARE(strategy.size(), 32);

        WatchedFileSet fileSet;
        fileSet.setPaths({jsonDir + QStringLiteral("/item-00.json")});

        const QString lookupId = QStringLiteral("item-15");
        const QString missId = QStringLiteral("missing");

        {
            qsizetype sinkCount = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                sinkCount += loader.entries().size();
                sinkCount += loader.registeredCount();
                sinkCount += strategy.packs().size();
                sinkCount += strategy.packIds().size();
                sinkCount += strategy.size();
                sinkCount += strategy.contains(lookupId) ? 1 : 0;
                sinkCount += strategy.contains(missId) ? 1 : 0;
                sinkCount += fileSet.paths().size();
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sinkCount, qsizetype(64) * (32 + 32 + 32 + 32 + 32 + 1 + 0 + 1));
        }
#endif
    }
};

QTEST_MAIN(TestFsLoaderDoD)
#include "test_fsloader_dod.moc"
