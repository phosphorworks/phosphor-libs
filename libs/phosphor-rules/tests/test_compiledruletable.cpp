// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "RuleTestHelpers.h"

#include <PhosphorRules/CompiledRuleTable.h>
#include <PhosphorRules/FieldRegistry.h>

#include <QScopeGuard>
#include <QTest>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <memory_resource>
#include <new>
#include <utility>

#if defined(__SANITIZE_ADDRESS__)
#define PHOSPHOR_RULES_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PHOSPHOR_RULES_ASAN 1
#endif
#endif

namespace {

std::atomic<bool> g_countAllocations{false};
std::atomic<size_t> g_allocationCount{0};

} // namespace

#if !defined(PHOSPHOR_RULES_ASAN)
// Tracks global operator new allocations across this test binary and
// libPhosphorRules.so. Calls std::abort() on allocation failure because this
// repository builds with -fno-exceptions.
__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (g_countAllocations.load(std::memory_order_relaxed)) {
        g_allocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}
#endif

using namespace PhosphorRules;
using namespace PhosphorRules::TestHelpers;
using namespace PhosphorRules::TestVocabulary;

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

} // namespace

class TestCompiledRuleTable : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        TestVocabulary::registerTestVocabulary();
        TestVocabulary::registerTestFields();
    }

    void testMatchCacheGenerationalHandlesAndEviction()
    {
        RuleMatchCache cache(3);

        ResolvedActions a1;
        a1.fillSlot(QStringLiteral("s1"), floatAction());
        ResolvedActions a2;
        a2.fillSlot(QStringLiteral("s2"), floatAction());
        ResolvedActions a3;
        a3.fillSlot(QStringLiteral("s3"), floatAction());
        ResolvedActions a4;
        a4.fillSlot(QStringLiteral("s4"), floatAction());

        const RuleCacheHandle h1 = cache.insert(QStringLiteral("w1"), a1);
        const RuleCacheHandle h2 = cache.insert(QStringLiteral("w2"), a2);
        const RuleCacheHandle h3 = cache.insert(QStringLiteral("w3"), a3);

        QVERIFY(h1.isValid());
        QVERIFY(cache.isValid(h1));
        QCOMPARE(cache.size(), 3);
        const ResolvedActions* g1 = cache.get(h1);
        QVERIFY(g1 != nullptr);
        QCOMPARE(*g1, a1);
        QCOMPARE(cache.lookupHandle(QStringLiteral("w2")), h2);

        // Overwriting w1 at capacity must not evict w2 and must refresh w1's FIFO position.
        const RuleCacheHandle h1Updated = cache.insert(QStringLiteral("w1"), a4);
        QCOMPARE(h1Updated, h1);
        QCOMPARE(cache.size(), 3);
        const ResolvedActions* w1 = cache.find(QStringLiteral("w1"));
        QVERIFY(w1 != nullptr);
        QCOMPARE(*w1, a4);
        QVERIFY(cache.find(QStringLiteral("w2")) != nullptr);
        QVERIFY(cache.find(QStringLiteral("w3")) != nullptr);

        // Inserting w4 now evicts w2 (the oldest entry) and invalidates h2.
        const RuleCacheHandle h4 = cache.insert(QStringLiteral("w4"), a2);
        QCOMPARE(cache.size(), 3);
        QVERIFY(cache.find(QStringLiteral("w2")) == nullptr);
        QVERIFY(!cache.isValid(h2));
        QVERIFY(cache.get(h2) == nullptr);
        QVERIFY(cache.isValid(h4));
        QVERIFY(cache.isValid(h1));
        QVERIFY(cache.isValid(h3));

        // Slot reuse reclaims h2's slot with a bumped generation.
        QCOMPARE(h4.index, h2.index);
        QVERIFY(h4.generation != h2.generation);

        // Targeted eviction by handle and by key.
        QVERIFY(cache.evict(h3));
        QVERIFY(!cache.evict(h3));
        QVERIFY(!cache.isValid(h3));
        QCOMPARE(cache.size(), 2);

        QVERIFY(cache.evict(QStringLiteral("w1")));
        QVERIFY(!cache.evict(QStringLiteral("w1")));
        QCOMPARE(cache.size(), 1);

        // Clear invalidates remaining handles.
        cache.clear();
        QCOMPARE(cache.size(), 0);
        QVERIFY(!cache.isValid(h4));
        QVERIFY(cache.get(h4) == nullptr);
    }

    void testMatchCacheZeroCapacity()
    {
        RuleMatchCache cache(0);
        cache.reserve(64);
        ResolvedActions a;
        a.fillSlot(QStringLiteral("s"), floatAction());
        const RuleCacheHandle h = cache.insert(QStringLiteral("w1"), a);
        QVERIFY(!h.isValid());
        QCOMPARE(cache.size(), 0);
        QVERIFY(cache.find(QStringLiteral("w1")) == nullptr);
    }

    void testMatchCacheMoveAndReuseMovedFrom()
    {
        ResolvedActions a1;
        a1.fillSlot(QStringLiteral("s1"), floatAction());
        ResolvedActions a2;
        a2.fillSlot(QStringLiteral("s2"), borderWidth(4));

        RuleMatchCache source(4);
        const RuleCacheHandle h1 = source.insert(QStringLiteral("w1"), a1);
        const RuleCacheHandle h2 = source.insert(QStringLiteral("w2"), a2);
        QCOMPARE(source.size(), 2);

        // Move-construct and verify destination preserves entries and handles.
        RuleMatchCache moved(std::move(source));
        QCOMPARE(moved.size(), 2);
        QVERIFY(moved.isValid(h1));
        QVERIFY(moved.isValid(h2));
        const ResolvedActions* m1 = moved.get(h1);
        QVERIFY(m1 != nullptr);
        QCOMPARE(*m1, a1);

        // Moved-from cache must be empty and safely reusable for insert and FIFO eviction.
        QCOMPARE(source.size(), 0);
        QVERIFY(!source.isValid(h1));
        for (int i = 0; i < 6; ++i) {
            const RuleCacheHandle h = source.insert(QStringLiteral("reused-%1").arg(i), a1);
            QVERIFY(h.isValid());
            QVERIFY(source.get(h) != nullptr);
        }
        QCOMPARE(source.size(), 4);
        QVERIFY(source.find(QStringLiteral("reused-0")) == nullptr);
        QVERIFY(source.find(QStringLiteral("reused-5")) != nullptr);

        // Move-assign into an existing cache and verify moved-from remains reusable.
        RuleMatchCache assigned(4);
        assigned.insert(QStringLiteral("old"), a2);
        assigned = std::move(moved);
        QCOMPARE(assigned.size(), 2);
        QVERIFY(assigned.find(QStringLiteral("w2")) != nullptr);
        QCOMPARE(moved.size(), 0);
        const RuleCacheHandle hFresh = moved.insert(QStringLiteral("fresh"), a2);
        QVERIFY(moved.isValid(hFresh));
        QCOMPARE(moved.size(), 1);
    }

    void testMatchCacheBackwardShiftStress()
    {
        RuleMatchCache cache(512);
        QList<QString> keys;
        keys.reserve(256);
        for (int i = 0; i < 256; ++i) {
            keys.append(QStringLiteral("win-%1").arg(i));
            ResolvedActions a;
            a.fillSlot(QStringLiteral("slot"), borderWidth(i));
            cache.insert(keys.last(), a);
        }
        QCOMPARE(cache.size(), 256);

        // Remove every even key to force linear-probing backward shifts across clusters.
        for (int i = 0; i < 256; i += 2) {
            QVERIFY(cache.evict(keys.at(i)));
        }
        QCOMPARE(cache.size(), 128);

        for (int i = 0; i < 256; ++i) {
            const ResolvedActions* found = cache.find(keys.at(i));
            if (i % 2 == 0) {
                QVERIFY(found == nullptr);
            } else {
                QVERIFY(found != nullptr);
                const auto act = found->slot(QStringLiteral("slot"));
                QVERIFY(act.has_value());
                QCOMPARE(act->params.value(QString(ActionParam::Value)).toInt(), i);
            }
        }
    }

    void testUnicodeAndAsciiStringParity()
    {
        RuleSet set;
        set.addRule(
            makeRule(QStringLiteral("ascii-eq"), 100,
                     MatchExpression::makeLeaf(Field::AppId, Operator::Equals, QStringLiteral("Org.Example.App")),
                     {borderWidth(1)}));
        set.addRule(makeRule(QStringLiteral("ascii-contains"), 90,
                             MatchExpression::makeLeaf(Field::Title, Operator::Contains, QStringLiteral("k")),
                             {borderColor(QStringLiteral("#111111"))}));
        set.addRule(makeRule(QStringLiteral("unicode-contains"), 80,
                             MatchExpression::makeLeaf(Field::WindowClass, Operator::Contains, QStringLiteral("CAFÉ")),
                             {borderColorInactive(QStringLiteral("#222222"))}));
        set.addRule(
            makeRule(QStringLiteral("starts-ends"), 70,
                     MatchExpression::makeAll({
                         MatchExpression::makeLeaf(Field::DesktopFile, Operator::StartsWith, QStringLiteral("ORG.")),
                         MatchExpression::makeLeaf(Field::DesktopFile, Operator::EndsWith, QStringLiteral(".DESKTOP")),
                     }),
                     {floatAction()}));

        CompiledRuleTable table;
        table.compile(set);

        // Subject containing Kelvin sign U+212A (case-folds to 'k' in Unicode)
        // must fall back to Qt's Unicode comparison and match `Contains "k"`.
        WindowQuery q;
        q.appId = QStringLiteral("org.example.app");
        q.title = QStringLiteral("Temp 300\u212A");
        q.windowClass = QStringLiteral("my-caf\u00E9-app");
        q.desktopFile = QStringLiteral("org.example.desktop");

        for (uint32_t i = 0; i < table.ruleCount(); ++i) {
            const uint32_t src = table.sourceRuleIndex(i);
            QCOMPARE(table.evaluateRule(i, q), set.rules().at(static_cast<qsizetype>(src)).match.evaluate(q));
        }

        const ResolvedActions resolved = table.resolve(q);
        QVERIFY(resolved.hasSlot(QString(ActionSlot::BorderWidth)));
        QVERIFY(resolved.hasSlot(QString(ActionSlot::BorderColorActive)));
        QVERIFY(resolved.hasSlot(QString(ActionSlot::BorderColorInactive)));
        QVERIFY(resolved.hasSlot(QString(ActionSlot::Float)));
    }

    void testMoreThan64UniqueSlots()
    {
        // Register a dynamic-slot action so one rule set exercises > 64 distinct
        // slots (the wide PMR bitset path in CompiledRuleTable::resolveInto).
        const QString dynType = QStringLiteral("testDynamicSlot");
        ActionRegistry::instance().registerAction(ActionDescriptor{
            .type = dynType,
            .slotFor =
                [](const QJsonObject& p) {
                    return p.value(QStringLiteral("slot")).toString();
                },
            .validate =
                [](const QJsonObject& p) {
                    return !p.value(QStringLiteral("slot")).toString().isEmpty();
                },
            .allowedKeys = {QStringLiteral("slot"), QStringLiteral("val")},
        });
        const auto cleanup = qScopeGuard([&dynType]() {
            ActionRegistry::instance().unregisterAction(dynType);
        });

        RuleSet set;
        for (int i = 0; i < 80; ++i) {
            RuleAction act;
            act.type = dynType;
            act.params.insert(QStringLiteral("slot"), QStringLiteral("dyn-slot-%1").arg(i));
            act.params.insert(QStringLiteral("val"), i);
            set.addRule(makeRule(QStringLiteral("dyn-%1").arg(i), 1000 - i, MatchExpression{}, {act}));
        }
        // Duplicate lower-priority rule for slot 70 must lose to priority 930.
        RuleAction dup;
        dup.type = dynType;
        dup.params.insert(QStringLiteral("slot"), QStringLiteral("dyn-slot-70"));
        dup.params.insert(QStringLiteral("val"), 9999);
        set.addRule(makeRule(QStringLiteral("dup-70"), 1, MatchExpression{}, {dup}));

        RuleEvaluator eval(set);
        const ResolvedActions resolved = eval.resolve(WindowQuery{});
        QCOMPARE(resolved.filledSlots().size(), 80);
        const auto slot70 = resolved.slot(QStringLiteral("dyn-slot-70"));
        QVERIFY(slot70.has_value());
        QCOMPARE(slot70->params.value(QStringLiteral("val")).toInt(), 70);
    }

    void testRegistryMutationInvalidatesEvaluatorCache()
    {
        const QString mutType = QStringLiteral("testMutableSlot");
        ActionRegistry::instance().registerAction(ActionDescriptor{
            .type = mutType,
            .slotFor =
                [](const QJsonObject&) {
                    return QStringLiteral("slot-before");
                },
            .validate =
                [](const QJsonObject&) {
                    return true;
                },
        });
        const auto cleanup = qScopeGuard([&mutType]() {
            ActionRegistry::instance().unregisterAction(mutType);
        });

        RuleAction act;
        act.type = mutType;
        RuleSet set;
        set.addRule(makeRule(QStringLiteral("mut"), 10, MatchExpression{}, {act}));
        RuleEvaluator eval(set);

        const QString winId = QStringLiteral("org.example.App|1");
        const ResolvedActions before = eval.resolveCached(winId, WindowQuery{});
        QVERIFY(before.hasSlot(QStringLiteral("slot-before")));
        QVERIFY(!before.hasSlot(QStringLiteral("slot-after")));

        // Re-registering the action descriptor bumps ActionRegistry::revision(),
        // which invalidates both the compiled table and match cache.
        ActionRegistry::instance().registerAction(ActionDescriptor{
            .type = mutType,
            .slotFor =
                [](const QJsonObject&) {
                    return QStringLiteral("slot-after");
                },
            .validate =
                [](const QJsonObject&) {
                    return true;
                },
        });

        QVERIFY(!eval.resolveCachedIfPresent(winId).has_value());
        const ResolvedActions after = eval.resolveCached(winId, WindowQuery{});
        QVERIFY(!after.hasSlot(QStringLiteral("slot-before")));
        QVERIFY(after.hasSlot(QStringLiteral("slot-after")));
    }

    void testRuleEvaluatorCopyConstructible()
    {
        RuleSet set;
        set.addRule(makeRule(QStringLiteral("deco-optout"), 500, MatchExpression{}, {excludeDecorationsAction()}));
        set.addRule(makeRule(QStringLiteral("restore"), 100, MatchExpression{}, {restorePosition(true)}));

        RuleEvaluator original(set);
        original.setTerminalActionScope({QString(ActionType::Exclude)});
        original.resolveCached(QStringLiteral("org.example.App|1"), WindowQuery{});
        QCOMPARE(original.cacheSize(), 1);

        // Copy preserves bound set and terminal scope while starting with an empty cache.
        RuleEvaluator copy(original);
        QCOMPARE(copy.cacheSize(), 0);
        const ResolvedActions resolved = copy.resolve(WindowQuery{});
        QVERIFY(!resolved.isExcluded());
        QVERIFY(resolved.hasSlot(QString(ActionSlot::RestorePosition)));
    }

    void testResolvedActionsOrderIndependentEquality()
    {
        ResolvedActions a;
        a.fillSlot(QStringLiteral("first"), floatAction());
        a.fillSlot(QStringLiteral("second"), borderWidth(2));

        ResolvedActions b;
        b.fillSlot(QStringLiteral("second"), borderWidth(2));
        b.fillSlot(QStringLiteral("first"), floatAction());

        QVERIFY(a == b);
        QCOMPARE(a.filledSlots(), QStringList({QStringLiteral("first"), QStringLiteral("second")}));
    }

    void testZeroSteadyStateHeapAllocations()
    {
#if !defined(PHOSPHOR_RULES_ASAN)
        // Positive baseline: confirm our global operator new interposition
        // observes real operator new allocations originating inside libPhosphorRules.so.
        {
            RuleMatchCache probeCache(64);
            const ResolvedActions probeAction;
            ScopedAllocationCounter probe;
            probeCache.insert(QStringLiteral("probe-key"), probeAction);
            const size_t probeAllocs = probe.stop();
            QVERIFY(probeAllocs > 0);
        }
#endif

        // Build a 100-rule set exercising built-in string, int, bool, enum, and composite trees.
        RuleSet set;
        for (int i = 0; i < 100; ++i) {
            set.addRule(makeRule(
                QStringLiteral("rule-%1").arg(i), i,
                MatchExpression::makeAll({
                    MatchExpression::makeLeaf(Field::WindowClass, Operator::Contains, QStringLiteral("app-%1").arg(i)),
                    MatchExpression::makeAny({
                        MatchExpression::makeLeaf(Field::Width, Operator::GreaterThan, 400),
                        MatchExpression::makeLeaf(Field::IsFocused, Operator::Equals, true),
                        MatchExpression::makeLeaf(Field::WindowType, Operator::Equals,
                                                  static_cast<int>(PhosphorProtocol::WindowType::Dialog)),
                    }),
                    MatchExpression::makeNone({
                        MatchExpression::makeLeaf(Field::ScreenId, Operator::Equals, QStringLiteral("eDP-1")),
                    }),
                }),
                {floatAction()}));
        }
        set.addRule(
            makeRule(QStringLiteral("catch-all"), 0, MatchExpression{}, {engineMode(QStringLiteral("snapping"))}));

        CompiledRuleTable table;
        table.compile(set);

        WindowQuery q;
        q.appId = QStringLiteral("org.example.App");
        q.windowClass = QStringLiteral("app-42");
        q.width = 1280;
        q.isFocused = false;
        q.windowType = PhosphorProtocol::WindowType::Normal;
        q.screenId = QStringLiteral("DP-2");
        q.virtualDesktop = 1;

        std::array<std::byte, 4096> stackBuf;
        std::pmr::monotonic_buffer_resource arena(stackBuf.data(), stackBuf.size());
        std::pmr::vector<CompiledRuleTable::CompiledSlotHit> hits(&arena);
        hits.reserve(16);
        bool excluded = false;

        // Warm up once, then verify 0 operator new allocations across steady-state queries.
        table.resolveInto(q, hits, excluded);
        QCOMPARE(hits.size(), static_cast<size_t>(2));
        QVERIFY(!excluded);

        const QSet<Field> targetFields = {Field::IsTransient, Field::IsModal};
        bool allAnyTrue = true;
        bool anyTargeted = false;
        bool allTopMatch42 = true;
        size_t evalAllocs = 0;
        {
            ScopedAllocationCounter counter;
            for (int i = 0; i < 64; ++i) {
                table.resolveInto(q, hits, excluded);
                allAnyTrue = allAnyTrue && table.hasAnyMatch(q);
                anyTargeted = anyTargeted || table.hasMatchTargetingFields(q, targetFields);
                const auto top = table.highestPriorityMatchIndex(q);
                allTopMatch42 = allTopMatch42 && top.has_value() && (*top == 42U);
            }
            evalAllocs = counter.stop();
        }
        QVERIFY(allAnyTrue);
        QVERIFY(!anyTargeted);
        QVERIFY(allTopMatch42);
#if !defined(PHOSPHOR_RULES_ASAN)
        QCOMPARE(evalAllocs, static_cast<size_t>(0));
#else
        Q_UNUSED(evalAllocs);
#endif

        // Verify zero steady-state operator new allocations in RuleMatchCache after reserve().
        RuleMatchCache cache(32);
        cache.reserve(32);

        QList<QString> keys;
        keys.reserve(48);
        for (int i = 0; i < 48; ++i) {
            keys.append(QStringLiteral("org.example.App|win-%1").arg(i));
        }
        const ResolvedActions sampleResult = table.resolve(q);

        // Prime all 32 slots once.
        for (int i = 0; i < 32; ++i) {
            cache.insert(keys.at(i), sampleResult);
        }

        bool allCacheLookupsOk = true;
        size_t cacheAllocs = 0;
        {
            ScopedAllocationCounter counter;
            for (int round = 0; round < 4; ++round) {
                for (int i = 0; i < 48; ++i) {
                    const RuleCacheHandle h = cache.insert(keys.at(i), sampleResult);
                    allCacheLookupsOk =
                        allCacheLookupsOk && (cache.get(h) != nullptr) && (cache.find(keys.at(i)) != nullptr);
                }
                cache.clear();
            }
            cacheAllocs = counter.stop();
        }
        QVERIFY(allCacheLookupsOk);
#if !defined(PHOSPHOR_RULES_ASAN)
        QCOMPARE(cacheAllocs, static_cast<size_t>(0));
#else
        Q_UNUSED(cacheAllocs);
#endif
    }
};

QTEST_GUILESS_MAIN(TestCompiledRuleTable)
#include "test_compiledruletable.moc"
