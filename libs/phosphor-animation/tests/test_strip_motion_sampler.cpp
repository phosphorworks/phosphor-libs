// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAnimation/StripMotionSampler.h>

#include <QTest>

#include <cmath>

using PhosphorAnimation::StripMotionSampler;

class TestStripMotionSampler : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initialStateIsIdle()
    {
        StripMotionSampler s;
        QCOMPARE(s.timeAccumMs, qint64(0));
        QCOMPARE(s.lastPaintTimeMs, qint64(-1));
        QCOMPARE(s.smoothedVelocity, 0.0);
        QVERIFY(!s.holdsAfterSettle(1000));
    }

    void liveVelocitySmoothsAndAccumulatesTime()
    {
        StripMotionSampler s;
        QCOMPARE(s.sampleLive(0.0, 100), 0.0);
        QCOMPARE(s.timeAccumMs, qint64(0));

        // 16 px over 16 ms = 1000 px/s raw velocity.
        const qreal v1 = s.sampleLive(16.0, 116);
        QVERIFY(v1 > 0.0);
        QVERIFY(v1 < 1000.0);
        QCOMPARE(s.timeAccumMs, qint64(16));

        const qreal v2 = s.sampleLive(32.0, 132);
        QVERIFY(v2 > v1);
        QCOMPARE(s.timeAccumMs, qint64(32));
    }

    void batchJumpCompensationPreventsVelocitySpike()
    {
        StripMotionSampler s;
        s.sampleLive(100.0, 1000);
        // Simulate a 500 px discrete batch commit plus 16 px of spring motion.
        s.compensateBatchJump(500.0);
        const qreal v = s.sampleLive(616.0, 1016);
        const qreal expectedAlpha = 1.0 - std::exp(-16.0 / StripMotionSampler::kVelocitySmoothingTauMs);
        QVERIFY(std::abs(v - expectedAlpha * 1000.0) < 1e-6);
    }

    void largeGapSkipsVelocityUpdateAndTimeLeap()
    {
        StripMotionSampler s;
        s.sampleLive(0.0, 100);
        const qreal v1 = s.sampleLive(16.0, 116);
        const qint64 t1 = s.timeAccumMs;

        // Gap > kMaxVelocityDtMs restamps baseline without changing velocity or timeAccumMs.
        const qreal vGap = s.sampleLive(500.0, 116 + StripMotionSampler::kMaxVelocityDtMs + 50);
        QCOMPARE(vGap, v1);
        QCOMPARE(s.timeAccumMs, t1);
    }

    void settleFadeDecaysToZeroAndStops()
    {
        StripMotionSampler s;
        s.sampleLive(0.0, 100);
        s.sampleLive(32.0, 116);
        QVERIFY(s.holdsAfterSettle(132));

        const qreal f0 = s.sampleSettleFade(132);
        QVERIFY(f0 > 0.0);
        QVERIFY(s.holdsAfterSettle(180));

        const qreal fMid = s.sampleSettleFade(180);
        QVERIFY(fMid > 0.0);
        QVERIFY(fMid < f0);

        const qreal fEnd = s.sampleSettleFade(132 + StripMotionSampler::kSettleFadeMaxMs);
        QCOMPARE(fEnd, 0.0);
        QVERIFY(!s.holdsAfterSettle(132 + StripMotionSampler::kSettleFadeMaxMs));
    }

    void liveSampleCancelsSettleFadeAndResetClearsState()
    {
        StripMotionSampler s;
        s.sampleLive(0.0, 100);
        s.sampleLive(32.0, 116);
        s.sampleSettleFade(132);
        QVERIFY(s.settleFadeStartMs >= 0);

        s.sampleLive(48.0, 148);
        QCOMPARE(s.settleFadeStartMs, qint64(-1));

        s.reset();
        QCOMPARE(s.timeAccumMs, qint64(0));
        QCOMPARE(s.lastPaintTimeMs, qint64(-1));
        QCOMPARE(s.smoothedVelocity, 0.0);
    }
};

QTEST_GUILESS_MAIN(TestStripMotionSampler)
#include "test_strip_motion_sampler.moc"
