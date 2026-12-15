// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorServiceIdle/IdleStore.h>

#include <QtTest/QtTest>

#include <array>

using namespace PhosphorServiceIdle;

class IdleStoreTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initialStateAndHotLayout()
    {
        IdleStore store;
        QCOMPARE(sizeof(IdleHot), std::size_t(32));
        QCOMPARE(store.currentStage(), 0);
        QCOMPARE(store.stageCount(), 0);
        QVERIFY(!store.isIdle());
        QVERIFY(store.isMonitoringEnabled());
        QVERIFY(!store.isInhibited());
        QCOMPARE(store.activeInhibitionCount(), uint32_t(0));
        QCOMPARE(store.ladderGeneration(), uint64_t(0));
        QCOMPARE(store.stageRevision(), uint64_t(0));
        QVERIFY(store.currentStageName().isEmpty());
        QVERIFY(store.stageTimeoutsMs().empty());
        QVERIFY(store.stageNames().empty());
    }

    void stageSortingFilteringAndRedundantNoOp()
    {
        IdleStore store;
        const std::array<IdleStageSpec, 5> input = {{
            {QStringLiteral("off"), 900000},
            {QStringLiteral("badZero"), 0},
            {QStringLiteral("dim"), 300000},
            {QStringLiteral("badNeg"), -5},
            {QStringLiteral("lock"), 600000},
        }};

        const IdleTransition tx = store.setStages(input);
        QVERIFY(tx.accepted);
        QVERIFY(tx.stagesChanged);
        QVERIFY(tx.rebuildSources);
        QVERIFY(!tx.resumed);
        QVERIFY(!tx.currentStageChanged);
        QVERIFY(tx.ladderGeneration != 0);
        QVERIFY(tx.stageRevision != 0);
        QCOMPARE(store.stageCount(), 3);
        QCOMPARE(store.stageTimeoutsMs()[0], int64_t(300000));
        QCOMPARE(store.stageTimeoutsMs()[1], int64_t(600000));
        QCOMPARE(store.stageTimeoutsMs()[2], int64_t(900000));
        QCOMPARE(store.stageNames()[0], QStringLiteral("dim"));
        QCOMPARE(store.stageNames()[1], QStringLiteral("lock"));
        QCOMPARE(store.stageNames()[2], QStringLiteral("off"));

        // Same ladder in different order is a no-op.
        const std::array<IdleStageSpec, 3> reordered = {{
            {QStringLiteral("lock"), 600000},
            {QStringLiteral("dim"), 300000},
            {QStringLiteral("off"), 900000},
        }};
        const IdleTransition noopTx = store.setStages(reordered);
        QVERIFY(!noopTx.accepted);
        QCOMPARE(store.ladderGeneration(), tx.ladderGeneration);
        QCOMPARE(store.stageRevision(), tx.stageRevision);
    }

    void monotonicIdleAdvanceResumeAndGenerationGuards()
    {
        IdleStore store;
        const std::array<IdleStageSpec, 2> stages = {{
            {QStringLiteral("dim"), 300000},
            {QStringLiteral("lock"), 600000},
        }};
        const IdleTransition setTx = store.setStages(stages);
        const uint64_t gen = setTx.ladderGeneration;

        // Invalid generation and out-of-range stage indices are rejected.
        QVERIFY(!store.onStageIdled(0, 0).accepted);
        QVERIFY(!store.onStageIdled(gen + 1, 0).accepted);
        QVERIFY(!store.onStageIdled(gen, -1).accepted);
        QVERIFY(!store.onStageIdled(gen, 2).accepted);

        // Advance stage 0 -> 1, then stage 1 -> 2.
        const IdleTransition s1 = store.onStageIdled(gen, 0);
        QVERIFY(s1.accepted);
        QVERIFY(s1.idled);
        QVERIFY(s1.currentStageChanged);
        QCOMPARE(s1.currentStage, 1);
        QCOMPARE(store.currentStage(), 1);
        QVERIFY(store.isIdle());
        QCOMPARE(store.currentStageName(), QStringLiteral("dim"));

        // Equal or shallower stage is ignored.
        QVERIFY(!store.onStageIdled(gen, 0).accepted);

        const IdleTransition s2 = store.onStageIdled(gen, 1);
        QVERIFY(s2.accepted);
        QCOMPARE(store.currentStage(), 2);
        QCOMPARE(store.currentStageName(), QStringLiteral("lock"));
        QVERIFY(!store.onStageIdled(gen, 0).accepted);

        // Resume with wrong generation is rejected.
        QVERIFY(!store.onResumed(0).accepted);
        QVERIFY(!store.onResumed(gen + 1).accepted);

        // Valid resume resets once. Duplicate resume is rejected.
        const IdleTransition resTx = store.onResumed(gen);
        QVERIFY(resTx.accepted);
        QVERIFY(resTx.resumed);
        QVERIFY(resTx.currentStageChanged);
        QCOMPARE(store.currentStage(), 0);
        QVERIFY(!store.isIdle());
        QVERIFY(store.currentStageName().isEmpty());
        QVERIFY(!store.onResumed(gen).accepted);
    }

    void monitoringPauseAndClearWhileIdleResume()
    {
        IdleStore store;
        const std::array<IdleStageSpec, 1> stages = {{{QStringLiteral("dim"), 300000}}};
        const uint64_t gen1 = store.setStages(stages).ladderGeneration;
        QVERIFY(store.onStageIdled(gen1, 0).accepted);
        QCOMPARE(store.currentStage(), 1);

        // Disabling monitoring resets to active and bumps ladderGeneration.
        const IdleTransition pauseTx = store.setMonitoringEnabled(false);
        QVERIFY(pauseTx.accepted);
        QVERIFY(pauseTx.rebuildSources);
        QVERIFY(pauseTx.resumed);
        QVERIFY(pauseTx.currentStageChanged);
        QVERIFY(!store.isMonitoringEnabled());
        QCOMPARE(store.currentStage(), 0);
        QVERIFY(pauseTx.ladderGeneration != gen1);

        // Idled callbacks while monitoring is disabled are rejected even with current generation.
        QVERIFY(!store.onStageIdled(pauseTx.ladderGeneration, 0).accepted);
        QVERIFY(!store.onStageIdled(gen1, 0).accepted);

        // Redundant disable is a no-op.
        QVERIFY(!store.setMonitoringEnabled(false).accepted);

        // Re-enable, go idle, then clear stages -> must resume.
        const IdleTransition resumeMon = store.setMonitoringEnabled(true);
        QVERIFY(resumeMon.accepted);
        QVERIFY(!resumeMon.resumed);
        QVERIFY(store.onStageIdled(resumeMon.ladderGeneration, 0).accepted);
        const IdleTransition clearTx = store.setStages({});
        QVERIFY(clearTx.accepted);
        QVERIFY(clearTx.stagesChanged);
        QVERIFY(clearTx.resumed);
        QCOMPARE(store.currentStage(), 0);
        QCOMPARE(store.stageCount(), 0);
    }

    void generationalInhibitionHandlesAndUniqueCookies()
    {
        IdleStore store;
        QVERIFY(!store.isInhibitionAlive(IdleInhibitHandle{}));
        QVERIFY(!store.release(IdleInhibitHandle{}).accepted);
        QVERIFY(!store.releaseCookie(0).accepted);
        QVERIFY(!store.releaseCookie(-1).accepted);
        QVERIFY(!store.releaseCookie(999).accepted);

        const IdleInhibitResult a = store.inhibit();
        QVERIFY(a.accepted);
        QVERIFY(a.handle.isValid());
        QVERIFY(a.cookie > 0);
        QVERIFY(a.inhibitedChanged);
        QVERIFY(a.inhibited);
        QVERIFY(store.isInhibitionAlive(a.handle));
        QCOMPARE(store.activeInhibitionCount(), uint32_t(1));

        const IdleInhibitResult b = store.inhibit();
        QVERIFY(b.accepted);
        QVERIFY(!b.inhibitedChanged);
        QVERIFY(b.cookie != a.cookie);
        QVERIFY(b.handle != a.handle);
        QCOMPARE(store.activeInhibitionCount(), uint32_t(2));

        // Release first handle via cookie. Swap-and-pop keeps b valid and alive.
        const IdleInhibitResult relA = store.releaseCookie(a.cookie);
        QVERIFY(relA.accepted);
        QVERIFY(!relA.inhibitedChanged);
        QVERIFY(relA.inhibited);
        QVERIFY(!store.isInhibitionAlive(a.handle));
        QVERIFY(store.isInhibitionAlive(b.handle));
        const IdleInhibitResult staleHandle = store.release(a.handle);
        QVERIFY(!staleHandle.accepted);
        QVERIFY(staleHandle.inhibited);
        const IdleInhibitResult staleCookie = store.releaseCookie(a.cookie);
        QVERIFY(!staleCookie.accepted);
        QVERIFY(staleCookie.inhibited);
        const IdleInhibitResult badCookie = store.releaseCookie(-1);
        QVERIFY(!badCookie.accepted);
        QVERIFY(badCookie.inhibited);

        // Re-acquiring reuses slot 0 with a new generation and never reuses a.cookie.
        const IdleInhibitResult c = store.inhibit();
        QVERIFY(c.accepted);
        QCOMPARE(c.handle.index, a.handle.index);
        QVERIFY(c.handle.generation != a.handle.generation);
        QVERIFY(c.cookie != a.cookie && c.cookie != b.cookie);
        QVERIFY(!store.isInhibitionAlive(a.handle));
        QVERIFY(store.isInhibitionAlive(c.handle));

        // Release b by handle, then c by handle -> falling edge on last release.
        const IdleInhibitResult relB = store.release(b.handle);
        QVERIFY(relB.accepted);
        QVERIFY(!relB.inhibitedChanged);
        const IdleInhibitResult relC = store.release(c.handle);
        QVERIFY(relC.accepted);
        QVERIFY(relC.inhibitedChanged);
        QVERIFY(!relC.inhibited);
        QCOMPARE(store.activeInhibitionCount(), uint32_t(0));
    }

    void movedFromStoreResetsToValidEmptyState()
    {
        IdleStore source;
        const std::array<IdleStageSpec, 1> stages = {{{QStringLiteral("dim"), 300000}}};
        QVERIFY(source.setStages(stages).accepted);
        const IdleInhibitResult a = source.inhibit();
        const IdleInhibitResult b = source.inhibit();
        QVERIFY(source.release(a.handle).accepted);

        // Move construct out of a store with a non-empty free list.
        IdleStore moved(std::move(source));
        QVERIFY(moved.isInhibited());
        QVERIFY(moved.isInhibitionAlive(b.handle));
        QCOMPARE(moved.stageCount(), 1);

        // Moved-from store must be empty and safely reusable without OOB reads.
        QCOMPARE(source.stageCount(), 0);
        QCOMPARE(source.activeInhibitionCount(), uint32_t(0));
        QVERIFY(!source.isInhibited());
        const IdleInhibitResult fresh = source.inhibit();
        QVERIFY(fresh.accepted);
        QVERIFY(fresh.handle.isValid());
        QVERIFY(source.release(fresh.handle).accepted);
        QVERIFY(source.setStages(stages).accepted);

        // Move assign also resets the moved-from source.
        IdleStore assigned;
        assigned = std::move(moved);
        QVERIFY(assigned.isInhibited());
        QCOMPARE(moved.stageCount(), 0);
        QCOMPARE(moved.activeInhibitionCount(), uint32_t(0));
        QVERIFY(moved.inhibit().accepted);
    }
};

QTEST_GUILESS_MAIN(IdleStoreTest)
#include "test_idlestore.moc"
