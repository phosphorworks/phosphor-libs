// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/CompiledSchema.h>
#include <PhosphorConfig/IBackend.h>
#include <PhosphorConfig/IGroupPathResolver.h>
#include <PhosphorConfig/JsonBackend.h>
#include <PhosphorConfig/Schema.h>
#include <PhosphorConfig/Store.h>

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <new>
#include <utility>

#if defined(__SANITIZE_ADDRESS__)
#define PHOSPHOR_CONFIG_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PHOSPHOR_CONFIG_ASAN 1
#endif
#endif

namespace {

std::atomic<bool> g_countAllocations{false};
std::atomic<size_t> g_allocationCount{0};

} // namespace

#if !defined(PHOSPHOR_CONFIG_ASAN)
// Tracks global operator new allocations across this test binary and
// libPhosphorConfig.so. Calls std::abort() on allocation failure because this
// repository builds with -fno-exceptions.
__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size)
{
    if (g_countAllocations.load(std::memory_order_relaxed)) {
        g_allocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}
#endif

using namespace PhosphorConfig;

namespace {

struct ScopedAllocationCounter
{
    ScopedAllocationCounter()
    {
        g_allocationCount.store(0, std::memory_order_relaxed);
        g_countAllocations.store(true, std::memory_order_release);
    }

    ~ScopedAllocationCounter()
    {
        stop();
    }

    size_t stop()
    {
        g_countAllocations.store(false, std::memory_order_release);
        return g_allocationCount.load(std::memory_order_acquire);
    }
};

class CountingMemoryGroup : public IGroup
{
public:
    explicit CountingMemoryGroup(QHash<QString, QVariant>& map)
        : m_map(map)
    {
    }

    QString readString(const QString& key, const QString& defaultValue = {}) const override
    {
        return m_map.contains(key) ? m_map.value(key).toString() : defaultValue;
    }
    int readInt(const QString& key, int defaultValue = 0) const override
    {
        return m_map.contains(key) ? m_map.value(key).toInt() : defaultValue;
    }
    bool readBool(const QString& key, bool defaultValue = false) const override
    {
        return m_map.contains(key) ? m_map.value(key).toBool() : defaultValue;
    }
    double readDouble(const QString& key, double defaultValue = 0.0) const override
    {
        return m_map.contains(key) ? m_map.value(key).toDouble() : defaultValue;
    }
    QColor readColor(const QString& key, const QColor& defaultValue = {}) const override
    {
        return m_map.contains(key) ? m_map.value(key).value<QColor>() : defaultValue;
    }
    void writeString(const QString& key, const QString& value) override
    {
        m_map.insert(key, value);
    }
    void writeInt(const QString& key, int value) override
    {
        m_map.insert(key, value);
    }
    void writeBool(const QString& key, bool value) override
    {
        m_map.insert(key, value);
    }
    void writeDouble(const QString& key, double value) override
    {
        m_map.insert(key, value);
    }
    void writeColor(const QString& key, const QColor& value) override
    {
        m_map.insert(key, value);
    }
    bool hasKey(const QString& key) const override
    {
        return m_map.contains(key);
    }
    void deleteKey(const QString& key) override
    {
        m_map.remove(key);
    }
    QStringList keyList() const override
    {
        return m_map.keys();
    }

private:
    QHash<QString, QVariant>& m_map;
};

class CountingMemoryBackend : public IBackend
{
public:
    std::unique_ptr<IGroup> group(const QString& name) override
    {
        ++groupOpenCount;
        return std::make_unique<CountingMemoryGroup>(m_groups[name]);
    }
    void reparseConfiguration() override
    {
    }
    bool sync() override
    {
        return true;
    }
    void deleteGroup(const QString& name) override
    {
        m_groups.remove(name);
    }
    QString readRootString(const QString&, const QString& defaultValue = {}) const override
    {
        return defaultValue;
    }
    void writeRootString(const QString&, const QString&) override
    {
    }
    void removeRootKey(const QString&) override
    {
    }
    QStringList groupList() const override
    {
        return m_groups.keys();
    }

    int groupOpenCount = 0;

private:
    QHash<QString, QHash<QString, QVariant>> m_groups;
};

Schema makeFullTypeSchema()
{
    Schema s;
    s.version = 1;
    s.groups[QStringLiteral("General")] = {
        {QStringLiteral("Count"), 42, QMetaType::Int, {}, clampInt(0, 100)},
        {QStringLiteral("Enabled"), true, QMetaType::Bool},
        {QStringLiteral("Ratio"), 1.5, QMetaType::Double, {}, clampDouble(0.0, 10.0)},
        {QStringLiteral("Label"), QStringLiteral("hello"), QMetaType::QString},
        {QStringLiteral("Tint"), QColor(0x11, 0x22, 0x33, 0xFF), QMetaType::QColor},
        {QStringLiteral("Map"), QVariantMap{{QStringLiteral("a"), 1}}, QMetaType::QVariantMap},
        {QStringLiteral("List"), QVariantList{1, 2, 3}, QMetaType::QVariantList},
    };
    s.groups[QStringLiteral("Nested.Path.Deep")] = {
        {QStringLiteral("Gap"), 8, QMetaType::Int},
        {QStringLiteral("Flag"), false, QMetaType::Bool},
    };
    return s;
}

} // namespace

class TestCompiledSchema : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testGenerationalHandlesAndRecompileInvalidation()
    {
        Schema s = makeFullTypeSchema();
        CompiledSchema compiled(s);

        QCOMPARE(compiled.groupCount(), 2U);
        QCOMPARE(compiled.keyCount(), 9U);

        const KeyHandle hCount = compiled.findKey(QStringLiteral("General"), QStringLiteral("Count"));
        const GroupHandle hGeneral = compiled.findGroup(QStringLiteral("General"));
        QVERIFY(hCount.isValid());
        QVERIFY(compiled.isValid(hCount));
        QVERIFY(hGeneral.isValid());
        QVERIFY(compiled.isValid(hGeneral));
        QCOMPARE(compiled.defaultInt(hCount.index), 42);
        QVERIFY(compiled.hasValidator(hCount.index));

        QVERIFY(!compiled.findKey(QStringLiteral("General"), QStringLiteral("Missing")).isValid());
        QVERIFY(!compiled.findGroup(QStringLiteral("Missing")).isValid());

        // Recompiling bumps generation so prior handles become stale.
        const uint32_t oldGen = compiled.generation();
        compiled.compile(s);
        QVERIFY(compiled.generation() != oldGen);
        QVERIFY(!compiled.isValid(hCount));
        QVERIFY(!compiled.isValid(hGeneral));

        const KeyHandle hCountNew = compiled.findKey(QStringLiteral("General"), QStringLiteral("Count"));
        QVERIFY(compiled.isValid(hCountNew));
        QVERIFY(hCountNew.generation != hCount.generation);

        // Clear bumps generation and empties tables.
        compiled.clear();
        QCOMPARE(compiled.groupCount(), 0U);
        QCOMPARE(compiled.keyCount(), 0U);
        QVERIFY(!compiled.isValid(hCountNew));
    }

    void testDuplicateKeyFirstDeclarationWins()
    {
        Schema s;
        s.groups[QStringLiteral("G")] = {
            {QStringLiteral("K"), 10, QMetaType::Int},
            {QStringLiteral("K"), 99, QMetaType::Int},
        };
        CompiledSchema compiled(s);
        const KeyHandle h = compiled.findKey(QStringLiteral("G"), QStringLiteral("K"));
        QVERIFY(h.isValid());
        QCOMPARE(compiled.defaultInt(h.index), 10);
    }

    void testMoveAndReuseMovedFrom()
    {
        Schema s = makeFullTypeSchema();
        CompiledSchema source(s);
        const KeyHandle h = source.findKey(QStringLiteral("General"), QStringLiteral("Count"));
        QVERIFY(source.isValid(h));

        CompiledSchema dest(std::move(source));
        QVERIFY(dest.isValid(h));
        QCOMPARE(dest.defaultInt(h.index), 42);
        QCOMPARE(source.keyCount(), 0U);
        QVERIFY(!source.isValid(h));

        // Moved-from instance can be recompiled cleanly.
        source.compile(s);
        QCOMPARE(source.keyCount(), 9U);
        const KeyHandle hReused = source.findKey(QStringLiteral("General"), QStringLiteral("Count"));
        QVERIFY(source.isValid(hReused));
        QVERIFY(hReused.generation != h.generation);

        CompiledSchema assigned(s);
        const KeyHandle hPrior = assigned.findKey(QStringLiteral("General"), QStringLiteral("Count"));
        QVERIFY(assigned.isValid(hPrior));
        QVERIFY(hPrior.generation != h.generation);

        assigned = std::move(dest);
        QVERIFY(assigned.isValid(h));
        QVERIFY(!assigned.isValid(hPrior));
        QVERIFY(!dest.isValid(h));
        QCOMPARE(dest.keyCount(), 0U);
        QCOMPARE(dest.groupCount(), 0U);

        // Zero-generation handles and out-of-bounds applyValidator() fail closed.
        const KeyHandle zeroKey{0U, 0U};
        const GroupHandle zeroGroup{0U, 0U};
        QVERIFY(!zeroKey.isValid());
        QVERIFY(!zeroGroup.isValid());
        QCOMPARE(assigned.applyValidator(KeyHandle::kInvalidIndex, QVariant(77)), QVariant(77));
    }

    void testCrossStoreHandleRejected()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        JsonBackend backendA(tmp.filePath(QStringLiteral("a.json")));
        JsonBackend backendB(tmp.filePath(QStringLiteral("b.json")));
        Store storeA(&backendA, makeFullTypeSchema());
        Store storeB(&backendB, makeFullTypeSchema());

        const KeyHandle hA = storeA.keyHandle(QStringLiteral("General"), QStringLiteral("Count"));
        const KeyHandle hB = storeB.keyHandle(QStringLiteral("General"), QStringLiteral("Count"));
        QVERIFY(hA.isValid());
        QVERIFY(hB.isValid());
        QVERIFY(hA.generation != hB.generation);
        QVERIFY(!storeB.compiledSchema().isValid(hA));
        QCOMPARE(storeB.read<int>(hA), 0);
        QCOMPARE(storeB.read<int>(hB), 42);
    }

    void testJsonGroupExternalRootHonored()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        {
            auto g = backend.group(QStringLiteral("General"));
            g->writeInt(QStringLiteral("Val"), 100);
        }
        // Warm backend cache for General.
        QCOMPARE(backend.readGroupInt(QStringLiteral("General"), QStringLiteral("Val"), -1), 100);

        // Construct JsonGroup against an external QJsonObject rather than backend's root.
        QJsonObject externalRoot;
        externalRoot[QStringLiteral("General")] = QJsonObject{{QStringLiteral("Val"), 7}};
        {
            JsonGroup extGroup(externalRoot, QStringLiteral("General"), &backend);
            QCOMPARE(extGroup.readInt(QStringLiteral("Val"), -1), 7);
            extGroup.writeInt(QStringLiteral("Val"), 9);
            QCOMPARE(extGroup.readInt(QStringLiteral("Val"), -1), 9);
        }
        QCOMPARE(externalRoot.value(QStringLiteral("General")).toObject().value(QStringLiteral("Val")).toInt(), 9);
        QCOMPARE(backend.readGroupInt(QStringLiteral("General"), QStringLiteral("Val"), -1), 100);
    }

    void testStoreReadByHandleAllTypes()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, makeFullTypeSchema());

        const KeyHandle hCount = store.keyHandle(QStringLiteral("General"), QStringLiteral("Count"));
        const KeyHandle hEnabled = store.keyHandle(QStringLiteral("General"), QStringLiteral("Enabled"));
        const KeyHandle hRatio = store.keyHandle(QStringLiteral("General"), QStringLiteral("Ratio"));
        const KeyHandle hLabel = store.keyHandle(QStringLiteral("General"), QStringLiteral("Label"));
        const KeyHandle hTint = store.keyHandle(QStringLiteral("General"), QStringLiteral("Tint"));
        const KeyHandle hMap = store.keyHandle(QStringLiteral("General"), QStringLiteral("Map"));
        const KeyHandle hList = store.keyHandle(QStringLiteral("General"), QStringLiteral("List"));
        const KeyHandle hGap = store.keyHandle(QStringLiteral("Nested.Path.Deep"), QStringLiteral("Gap"));

        QCOMPARE(store.read<int>(hCount), 42);
        QCOMPARE(store.read<bool>(hEnabled), true);
        QCOMPARE(store.read<double>(hRatio), 1.5);
        QCOMPARE(store.read<QString>(hLabel), QStringLiteral("hello"));
        QCOMPARE(store.read<QColor>(hTint), QColor(0x11, 0x22, 0x33, 0xFF));
        QCOMPARE(store.read<QVariantMap>(hMap), QVariantMap({{QStringLiteral("a"), 1}}));
        QCOMPARE(store.read<QVariantList>(hList), QVariantList({1, 2, 3}));
        QCOMPARE(store.read<int>(hGap), 8);

        store.write(QStringLiteral("General"), QStringLiteral("Count"), 500); // clamped to 100
        store.write(QStringLiteral("Nested.Path.Deep"), QStringLiteral("Gap"), 16);
        QCOMPARE(store.read<int>(hCount), 100);
        QCOMPARE(store.read<int>(hGap), 16);

        // Stale / invalid handles return value-initialized defaults.
        const KeyHandle invalid{};
        const KeyHandle wrongGen{hCount.index, hCount.generation + 1U};
        QCOMPARE(store.read<int>(invalid), 0);
        QCOMPARE(store.read<int>(wrongGen), 0);
        QCOMPARE(store.read<bool>(invalid), false);
        QCOMPARE(store.read<double>(invalid), 0.0);
        QCOMPARE(store.read<QString>(invalid), QString());
        QCOMPARE(store.read<QColor>(invalid), QColor());
        QCOMPARE(store.read<QVariantMap>(invalid), QVariantMap());
        QCOMPARE(store.read<QVariantList>(invalid), QVariantList());
    }

    void testCustomBackendDefaultHooksDelegateToGroup()
    {
        CountingMemoryBackend backend;
        Store store(&backend, makeFullTypeSchema());

        store.write(QStringLiteral("General"), QStringLiteral("Count"), 77);
        backend.groupOpenCount = 0;

        QCOMPARE(store.read<int>(QStringLiteral("General"), QStringLiteral("Count")), 77);
        QVERIFY(store.hasExplicitValue(QStringLiteral("General"), QStringLiteral("Count")));
        QCOMPARE(backend.groupOpenCount, 2);
    }

    void testJsonBackendGroupCacheInvalidationAndCap()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));

        // Seed and read > 256 distinct groups to exercise the bounded GroupObjectCache cap reset.
        for (int i = 0; i < 300; ++i) {
            const QString group = QStringLiteral("Group%1").arg(i);
            auto g = backend.group(group);
            g->writeInt(QStringLiteral("v"), i);
        }
        for (int i = 0; i < 300; ++i) {
            const QString group = QStringLiteral("Group%1").arg(i);
            QCOMPARE(backend.readGroupInt(group, QStringLiteral("v"), -1), i);
        }

        // Overlay updates invalidate effective cache immediately.
        backend.setOverlay(QJsonObject{{QStringLiteral("Group10"), QJsonObject{{QStringLiteral("v"), 9999}}}});
        QCOMPARE(backend.readGroupInt(QStringLiteral("Group10"), QStringLiteral("v"), -1), 9999);

        backend.setOverlay(QJsonObject{});
        QCOMPARE(backend.readGroupInt(QStringLiteral("Group10"), QStringLiteral("v"), -1), 10);

        // Direct write invalidates stored cache immediately.
        {
            auto g = backend.group(QStringLiteral("Group10"));
            g->writeInt(QStringLiteral("v"), 1234);
        }
        QCOMPARE(backend.readGroupInt(QStringLiteral("Group10"), QStringLiteral("v"), -1), 1234);

        // Comma-separated r,g,b[,a] color parsing without QStringList allocation.
        {
            auto g = backend.group(QStringLiteral("Colors"));
            g->writeString(QStringLiteral("rgb"), QStringLiteral("10, 20, 30"));
            g->writeString(QStringLiteral("rgba"), QStringLiteral("10, 20, 30, 128"));
            g->writeString(QStringLiteral("badAlpha"), QStringLiteral("10, 20, 30, nope"));
        }
        QCOMPARE(backend.readGroupColor(QStringLiteral("Colors"), QStringLiteral("rgb")), QColor(10, 20, 30, 255));
        QCOMPARE(backend.readGroupColor(QStringLiteral("Colors"), QStringLiteral("rgba")), QColor(10, 20, 30, 128));
        QCOMPARE(backend.readGroupColor(QStringLiteral("Colors"), QStringLiteral("badAlpha")), QColor(10, 20, 30, 255));
    }

    void testZeroSteadyStateOperatorNewAllocations()
    {
#if !defined(PHOSPHOR_CONFIG_ASAN)
        // Positive control: confirm global operator new interposition observes
        // allocations originating inside libPhosphorConfig.so.
        {
            Schema s = makeFullTypeSchema();
            CompiledSchema probeSchema;
            ScopedAllocationCounter probe;
            probeSchema.compile(s);
            const size_t probeAllocs = probe.stop();
            QVERIFY(probeAllocs > 0);
        }
#endif

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, makeFullTypeSchema());
        store.write(QStringLiteral("General"), QStringLiteral("Enabled"), false);
        store.write(QStringLiteral("Nested.Path.Deep"), QStringLiteral("Gap"), 12);

        const QString gGeneral = QStringLiteral("General");
        const QString gDeep = QStringLiteral("Nested.Path.Deep");
        const QString kEnabled = QStringLiteral("Enabled");
        const QString kGap = QStringLiteral("Gap");
        const QString kFlag = QStringLiteral("Flag");

        const KeyHandle hEnabled = store.keyHandle(gGeneral, kEnabled);
        const KeyHandle hGap = store.keyHandle(gDeep, kGap);
        const KeyHandle hFlag = store.keyHandle(gDeep, kFlag);

        // Warm up JsonBackend's GroupObjectCache once.
        QCOMPARE(store.read<bool>(hEnabled), false);
        QCOMPARE(store.read<int>(hGap), 12);
        QCOMPARE(store.read<bool>(hFlag), false);
        QVERIFY(store.hasExplicitValue(gDeep, kGap));

        bool allOk = true;
        size_t steadyAllocs = 0;
        {
            ScopedAllocationCounter counter;
            for (int i = 0; i < 64; ++i) {
                const bool en = store.read<bool>(gGeneral, kEnabled);
                const int gap = store.read<int>(gDeep, kGap);
                const bool flag = store.read<bool>(hFlag);
                const int gapByHandle = store.read<int>(hGap);
                const bool hasGap = store.hasExplicitValue(gDeep, kGap);
                const KeyHandle found = store.compiledSchema().findKey(gDeep, kGap);
                allOk = allOk && (!en) && (gap == 12) && (!flag) && (gapByHandle == 12) && hasGap && (found == hGap);
            }
            steadyAllocs = counter.stop();
        }
        QVERIFY(allOk);
#if !defined(PHOSPHOR_CONFIG_ASAN)
        QCOMPARE(steadyAllocs, static_cast<size_t>(0));
#else
        Q_UNUSED(steadyAllocs);
#endif
    }
};

QTEST_GUILESS_MAIN(TestCompiledSchema)
#include "test_compiled_schema.moc"
