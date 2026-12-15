// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorOverlay/OverlayShellStore.h>

#include <QtTest/QtTest>

using namespace PhosphorOverlay;

class OverlayShellStoreTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initialStateAndHandleReuseBumpsGeneration()
    {
        OverlayShellStore store;
        QCOMPARE(sizeof(ShellHot), std::size_t(1));
        QVERIFY(store.isEmpty());
        QCOMPARE(store.count(), uint32_t(0));
        QCOMPARE(store.failureCount(), uint32_t(0));
        QVERIFY(!store.isValid(ShellHandle{}));
        QCOMPARE(store.stateFor(ShellHandle{}), nullptr);
        QCOMPARE(store.stateFor(QStringLiteral("DP-1")), nullptr);

        const ShellHandle h1 = store.getOrCreateHandle(QStringLiteral("DP-1"));
        const ShellHandle h2 = store.getOrCreateHandle(QStringLiteral("DP-2"));
        QVERIFY(h1.isValid());
        QVERIFY(h2.isValid());
        QCOMPARE(store.count(), uint32_t(2));
        QCOMPARE(store.handleFor(QStringLiteral("DP-1")), h1);
        QCOMPARE(store.handleFor(QStringLiteral("DP-2")), h2);

        // Idempotent getOrCreateHandle returns the exact same handle and pointer.
        const ShellState* const p2Before = store.stateFor(h2);
        QCOMPARE(store.getOrCreateHandle(QStringLiteral("DP-1")), h1);

        // Removing h1 swaps h2 into dense slot 0 without moving ShellState*.
        QVERIFY(store.remove(h1));
        QVERIFY(!store.isValid(h1));
        QCOMPARE(store.stateFor(h1), nullptr);
        QVERIFY(!store.remove(h1));
        QVERIFY(store.isValid(h2));
        QCOMPARE(store.stateFor(h2), p2Before);
        QCOMPARE(store.stateFor(QStringLiteral("DP-2")), p2Before);

        // Re-inserting reuses slot 0 with a new generation.
        const ShellHandle h3 = store.getOrCreateHandle(QStringLiteral("HDMI-A-1"));
        QCOMPARE(h3.index, h1.index);
        QVERIFY(h3.generation != h1.generation);
        QVERIFY(!store.isValid(h1));
        QVERIFY(store.isValid(h3));
    }

    void hotFlagsAndRekeySemantics()
    {
        OverlayShellStore store;
        const ShellHandle donor = store.getOrCreateHandle(QStringLiteral("DP-1"));
        const ShellHandle targetStale = store.getOrCreateHandle(QStringLiteral("DP-2"));
        const ShellState* const donorPtr = store.stateFor(donor);

        // Non-live donor cannot rekey.
        QVERIFY(!store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-2")));
        QVERIFY(!store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-1")));

        store.setFlag(donor, ShellHot::FlagLive, true);
        store.setFlag(donor, ShellHot::FlagAwaitingFirstFrame, true);
        QVERIFY(store.testFlag(donor, ShellHot::FlagLive));
        QVERIFY(store.testFlag(donor, ShellHot::FlagAwaitingFirstFrame));
        QVERIFY(!store.testFlag(donor, ShellHot::FlagKeyboardGrabDeferred));

        // Same-key rekey on a live entry is idempotent success.
        QVERIFY(store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-1")));

        // Live target refuses clobber.
        store.setFlag(targetStale, ShellHot::FlagLive, true);
        QVERIFY(!store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-2")));

        // Destroying donor or destroying target refuses rekey.
        store.setFlag(donor, ShellHot::FlagDestroying, true);
        QVERIFY(!store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-2")));
        store.setFlag(donor, ShellHot::FlagDestroying, false);
        store.setFlag(targetStale, ShellHot::FlagLive, false);
        store.setFlag(targetStale, ShellHot::FlagDestroying, true);
        QVERIFY(!store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-2")));
        store.setFlag(targetStale, ShellHot::FlagDestroying, false);

        // Drop the non-live target. The donor keeps its handle, ShellState*, and flags.
        store.markFailure(QStringLiteral("DP-1"));
        store.markFailure(QStringLiteral("DP-2"));
        QVERIFY(store.rekey(QStringLiteral("DP-1"), QStringLiteral("DP-2")));

        QVERIFY(!store.isValid(targetStale));
        QVERIFY(store.isValid(donor));
        QCOMPARE(store.handleFor(QStringLiteral("DP-2")), donor);
        QVERIFY(!store.hasState(QStringLiteral("DP-1")));
        QCOMPARE(store.stateFor(donor), donorPtr);
        QCOMPARE(store.stateFor(QStringLiteral("DP-2")), donorPtr);
        QVERIFY(store.testFlag(donor, ShellHot::FlagLive));
        QVERIFY(store.testFlag(donor, ShellHot::FlagAwaitingFirstFrame));
        QVERIFY(store.hasFailure(QStringLiteral("DP-1")));
        QVERIFY(!store.hasFailure(QStringLiteral("DP-2")));
    }

    void failureTrackingAndMovedFromReset()
    {
        OverlayShellStore store;
        store.markFailure(QStringLiteral("DP-1"));
        store.markFailure(QStringLiteral("DP-1"));
        store.markFailure(QStringLiteral("DP-2"));
        QCOMPARE(store.failureCount(), uint32_t(2));
        QVERIFY(store.hasFailure(QStringLiteral("DP-1")));
        QVERIFY(store.hasFailure(QStringLiteral("DP-2")));

        store.clearFailure(QStringLiteral("DP-1"));
        QCOMPARE(store.failureCount(), uint32_t(1));
        QVERIFY(!store.hasFailure(QStringLiteral("DP-1")));
        QVERIFY(store.hasFailure(QStringLiteral("DP-2")));

        const ShellHandle h = store.getOrCreateHandle(QStringLiteral("DP-2"));
        const ShellHandle dropped = store.getOrCreateHandle(QStringLiteral("eDP-1"));
        QVERIFY(store.remove(dropped));

        OverlayShellStore moved(std::move(store));
        QVERIFY(moved.isValid(h));
        QCOMPARE(moved.count(), uint32_t(1));
        QCOMPARE(moved.failureCount(), uint32_t(1));

        // Moved-from store must be empty and safely reusable.
        QVERIFY(store.isEmpty());
        QCOMPARE(store.failureCount(), uint32_t(0));
        const ShellHandle fresh = store.getOrCreateHandle(QStringLiteral("DP-3"));
        QVERIFY(fresh.isValid());
        QVERIFY(store.stateFor(fresh) != nullptr);
    }
};

QTEST_GUILESS_MAIN(OverlayShellStoreTest)
#include "test_overlayshellstore.moc"
