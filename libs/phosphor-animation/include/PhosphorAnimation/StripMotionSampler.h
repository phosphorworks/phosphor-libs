// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QtGlobal>

#include <cmath>

namespace PhosphorAnimation {

/**
 * @brief Velocity, gap, time, and settle-fade arithmetic for strip motion passes.
 *
 * One sampler tracks one armed output without compositor dependencies:
 *
 * 1. Velocity: finite difference of the view offset across painted frames,
 *    smoothed by a one-pole filter so per-frame jitter does not spike blur.
 * 2. Batch-jump compensation: a discrete scroll step shifts the committed
 *    spring offset in one frame with no elapsed time. Call
 *    compensateBatchJump() with the committed delta so the finite difference
 *    sees only visual spring motion.
 * 3. Gap discipline: intervals longer than kMaxVelocityDtMs skip the velocity
 *    update and restamp the baseline so paint stalls do not spike velocity or
 *    leap accumulated time.
 * 4. Monotonic time: timeAccumMs sums painted-frame intervals so pause gaps do
 *    not jump time-driven effects forward on resume.
 * 5. Settle fade: decays the last live velocity exponentially after the spring
 *    settles so velocity-driven effects avoid a one-frame pop.
 */
struct StripMotionSampler
{
    /// One-pole velocity smoothing time constant in milliseconds.
    static constexpr qreal kVelocitySmoothingTauMs = 30.0;
    /// Longest interval accepted by the live velocity estimator in milliseconds.
    static constexpr qint64 kMaxVelocityDtMs = 100;
    /// Exponential decay time constant for the post-settle velocity fade in milliseconds.
    static constexpr qreal kSettleFadeTauMs = 45.0;
    /// Hard duration cap for the post-settle velocity fade in milliseconds.
    static constexpr qint64 kSettleFadeMaxMs = 200;
    /// Maximum idle gap before settle during which a fade may start, in milliseconds.
    static constexpr qint64 kSettleStartWindowMs = 250;
    /// Minimum speed (logical px/s) that starts a post-settle fade.
    static constexpr qreal kSettleVelocityEps = 1.0;

    /// Accumulated painted-frame time in milliseconds (iTime = timeAccumMs / 1000.0).
    qint64 timeAccumMs = 0;
    /// Previous painted frame timestamp in milliseconds (-1 means no baseline).
    qint64 lastPaintTimeMs = -1;
    /// Previous painted view offset in logical pixels.
    qreal lastOffsetPx = 0.0;
    /// Smoothed view velocity in logical pixels per second.
    qreal smoothedVelocity = 0.0;
    /// Timestamp when settle fade began in milliseconds (-1 means not fading).
    qint64 settleFadeStartMs = -1;
    /// Frozen velocity captured at settle-fade start in logical pixels per second.
    qreal settleVelocity = 0.0;

    /// Reset all baselines and accumulated time for a fresh motion leg.
    void reset()
    {
        *this = StripMotionSampler();
    }

    /// Shift the offset baseline by a discrete committed batch delta in logical pixels.
    void compensateBatchJump(qreal deltaPx)
    {
        if (lastPaintTimeMs >= 0) {
            lastOffsetPx += deltaPx;
        }
    }

    /// Record one painted frame while the spring is active and return smoothed velocity (logical px/s).
    qreal sampleLive(qreal offsetPx, qint64 nowMs)
    {
        if (lastPaintTimeMs >= 0) {
            const qint64 rawDt = nowMs - lastPaintTimeMs;
            if (rawDt > 0 && rawDt <= kMaxVelocityDtMs) {
                const qreal dtMs = qreal(rawDt);
                const qreal rawVelocity = (offsetPx - lastOffsetPx) / (dtMs / 1000.0);
                const qreal alpha = 1.0 - std::exp(-dtMs / kVelocitySmoothingTauMs);
                smoothedVelocity += alpha * (rawVelocity - smoothedVelocity);
                timeAccumMs += rawDt;
            }
        }
        lastOffsetPx = offsetPx;
        lastPaintTimeMs = nowMs;
        settleFadeStartMs = -1;
        return smoothedVelocity;
    }

    /// Return true while a settle fade is active or eligible to start.
    [[nodiscard]] bool holdsAfterSettle(qint64 nowMs) const
    {
        if (settleFadeStartMs >= 0) {
            return nowMs - settleFadeStartMs < kSettleFadeMaxMs;
        }
        return lastPaintTimeMs >= 0 && (nowMs - lastPaintTimeMs) < kSettleStartWindowMs
            && std::abs(smoothedVelocity) > kSettleVelocityEps;
    }

    /// Advance one painted frame of the settle fade and return the decayed velocity (logical px/s).
    qreal sampleSettleFade(qint64 nowMs)
    {
        if (settleFadeStartMs < 0) {
            settleFadeStartMs = nowMs;
            settleVelocity = smoothedVelocity;
        }
        const qint64 elapsed = qMax<qint64>(0, nowMs - settleFadeStartMs);
        if (elapsed >= kSettleFadeMaxMs) {
            smoothedVelocity = 0.0;
            return 0.0;
        }
        if (lastPaintTimeMs >= 0) {
            timeAccumMs += qBound<qint64>(0, nowMs - lastPaintTimeMs, kMaxVelocityDtMs);
        }
        lastPaintTimeMs = nowMs;
        const qreal faded = settleVelocity * std::exp(-qreal(elapsed) / kSettleFadeTauMs);
        smoothedVelocity = faded;
        return faded;
    }
};

} // namespace PhosphorAnimation
