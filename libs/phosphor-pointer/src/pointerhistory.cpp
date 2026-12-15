// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPointer/PointerHistory.h>

#include <PhosphorShaders/BaseUniforms.h>

#include <QVector2D>
#include <QVector4D>

#include <algorithm>
#include <cmath>

namespace PhosphorPointerShaders {

namespace {

int buttonCode(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton:
        return 1;
    case Qt::RightButton:
        return 2;
    case Qt::MiddleButton:
        return 3;
    default:
        return 0;
    }
}

int buttonsMask(Qt::MouseButtons buttons)
{
    int mask = 0;
    if (buttons & Qt::LeftButton) {
        mask |= 1;
    }
    if (buttons & Qt::RightButton) {
        mask |= 2;
    }
    if (buttons & Qt::MiddleButton) {
        mask |= 4;
    }
    return mask;
}

/// First of left / right / middle present in @p set, or NoButton.
Qt::MouseButton firstOf(Qt::MouseButtons set)
{
    for (Qt::MouseButton b : {Qt::LeftButton, Qt::RightButton, Qt::MiddleButton}) {
        if (set & b) {
            return b;
        }
    }
    return Qt::NoButton;
}

} // namespace

PointerHistory::PointerHistory() = default;

double PointerHistory::secondsBetween(qint64 laterMs, qint64 earlierMs) noexcept
{
    return static_cast<double>(laterMs - earlierMs) / 1000.0;
}

void PointerHistory::setTrailSeconds(double seconds)
{
    // Both ends, and non-finite rejected outright. This is exported API, and
    // the cast below is undefined for an infinity, a NaN or anything past
    // qint64's range — the JSON boundary happens to clamp every value that
    // reaches it today, but that is the caller's discipline, not this
    // function's. kMaxTrailSeconds is far past any useful window and exists
    // only to keep the arithmetic defined.
    m_trailSeconds = std::isfinite(seconds) ? std::clamp(seconds, 0.0, kMaxTrailSeconds) : 0.0;
    // kCapacity samples span kCapacity - 1 gaps. Rounded up so the ring
    // covers at least the window rather than falling one sample short of it.
    const auto spread = static_cast<qint64>(std::ceil(m_trailSeconds * 1000.0 / (kCapacity - 1)));
    m_sampleIntervalMs = std::max(kMinSampleGapMs, spread);
}

double PointerHistory::speedOver(const QPointF& earlierPos, qint64 earlierMs, const QPointF& devicePx,
                                 qint64 nowMs) noexcept
{
    // Speed only over a usable pairing. A gap at or past the hold is the
    // pointer coming back from parked, and dividing over the idle time would
    // report the first move as a crawl and open a speed-gated pack one sample
    // late, so it records 0 and lets the next pair speak. A gap of zero or
    // less never reaches here from notePointer (such an event carries the
    // previous speed instead); the guard stays so the function is safe for
    // any caller.
    const qint64 gapMs = nowMs - earlierMs;
    if (gapMs <= 0 || gapMs >= kVelocityHoldMs) {
        return 0.0;
    }
    const double dt = std::max(secondsBetween(nowMs, earlierMs), kVelocityMinDtSeconds);
    const double dx = devicePx.x() - earlierPos.x();
    const double dy = devicePx.y() - earlierPos.y();
    return std::sqrt(dx * dx + dy * dy) / dt;
}

void PointerHistory::notePointer(const QPointF& devicePx, qint64 nowMs)
{
    // Exported API, so the position is validated the way setTrailSeconds
    // validates its own argument. Without the finiteness guard, NaN fails the
    // squared-distance threshold and lands as a rest slot, while infinity
    // passes the threshold and poisons shader vertices and tangents. Neither
    // shipped host produces non-finite coordinates, and this boundary rejects
    // them unconditionally.
    if (!std::isfinite(devicePx.x()) || !std::isfinite(devicePx.y())) {
        return;
    }
    // Every speed here is read over the previous ACCEPTED motion event,
    // whether that one was appended or folded into the head. Before the
    // interval existed every event was a slot, so the previous slot was the
    // previous event; keeping the pairing at the event level keeps speed and
    // velocity meaning what they meant while the ring itself is spaced out.
    const bool hasPrev = m_hasMotion;
    const QPointF prevPos = m_lastEventPos;
    const qint64 prevMs = m_lastEventMs;
    // An event stamped at or before the previous accepted one has no dt to
    // divide over. It carries that event's speed and does NOT become the
    // pairing: the next event then pairs across both moves and reads the
    // true speed, where scoring it here would have left a zero on the head
    // for every event that shared a millisecond (see the header comment).
    //
    // A stamp behind the previous one by more than the hold is a different
    // thing entirely: a clock that stepped, not two events inside one
    // millisecond. It has to be ACCEPTED, because sameTick deliberately does
    // not advance the pairing — so treating a step as sameTick would leave
    // every event for the length of the step measured against the same frozen
    // stamp, accepting none of them, freezing the idle clock and letting the
    // trail expire under a pointer that is still moving. Re-anchoring adopts
    // the new timeline and starts a stroke, which is what a discontinuity is.
    const qint64 dtMs = hasPrev ? nowMs - prevMs : 0;
    const bool clockStepped = hasPrev && dtMs < -kVelocityHoldMs;
    const bool sameTick = hasPrev && dtMs <= 0 && !clockStepped;
    // A park (the hold or more since the previous event) starts a stroke, and
    // so does a clock step.
    const bool strokeStart = !hasPrev || clockStepped || (!sameTick && dtMs >= kVelocityHoldMs);
    // The speed is only needed on the paths that accept the event, so the
    // sqrt is not paid for a sub-pixel drop or a stationary append.
    const auto scoreSpeed = [&] {
        // A clock step has no dt to divide over and no meaningful pairing
        // across it, so the stroke restarts at rest rather than reporting a
        // speed computed from a negative interval.
        return !hasPrev || clockStepped ? 0.0
            : sameTick                  ? m_lastEventSpeed
                                        : speedOver(prevPos, prevMs, devicePx, nowMs);
    };
    const auto accept = [&](double speed) {
        if (sameTick) {
            // Never backwards: a stepped-back stamp carries the previous
            // event and must not rewind the idle clock with it.
            m_lastMotionMs = std::max(m_lastMotionMs, nowMs);
            return;
        }
        acceptEvent(devicePx, nowMs, speed, hasPrev, prevPos, prevMs);
    };
    if (m_count > 0) {
        const auto headSlot = static_cast<size_t>(m_head);
        // Measured against the last ACCEPTED event rather than the head slot:
        // a creep of under a pixel per sample interval would otherwise leave
        // stationary appends at each drifted position, never counting as
        // motion while the pointer was plainly moving. Against the event the
        // drift accumulates and is a move once it reaches a pixel.
        const double originX = hasPrev ? prevPos.x() : m_posX[headSlot];
        const double originY = hasPrev ? prevPos.y() : m_posY[headSlot];
        const double dx = devicePx.x() - originX;
        const double dy = devicePx.y() - originY;
        const bool moved = (dx * dx + dy * dy) >= (kMinSampleDistancePx * kMinSampleDistancePx);
        // Measured from the append, not the last refresh, or a continuously
        // moving pointer would refresh forever and never fill the ring. A
        // gap of zero or less is inside the interval too: the compositor's
        // clock is whole milliseconds and a fast mouse lands several events
        // in the append's own millisecond, so letting those append would
        // hand each one a slot and fill the ring the interval exists to
        // spread.
        const qint64 gapMs = nowMs - m_anchorMs[headSlot];
        // A clock step leaves the head's anchor on the OLD timeline, so the
        // gap reads negative and every following event looks like it landed
        // inside the interval. The discontinuity forces the append, and the
        // new slot re-anchors the ring.
        if (!clockStepped && gapMs < m_sampleIntervalMs) {
            // Inside the sample interval. The slot is not appended to, or the
            // ring would fill with a few ms of motion and the tail could never
            // reach the window; but the pointer has still moved, so the head
            // follows it in place. Its speed is re-read against the sample
            // behind it, the pairing a fresh append would have used.
            if (!moved) {
                // A sub-pixel drift is not motion: it neither moves the head
                // nor becomes the pairing for the next event.
                return;
            }
            const double speed = scoreSpeed();
            const uint32_t headBit = uint32_t{1} << static_cast<unsigned>(m_head);
            m_posX[headSlot] = devicePx.x();
            m_posY[headSlot] = devicePx.y();
            // Never backwards, for the same reason accept() guards the idle
            // clock: a stepped-back stamp must not put the head's age behind
            // the slot after it and invert the newest-first age ordering the
            // contract promises.
            m_timeMs[headSlot] = std::max(m_timeMs[headSlot], nowMs);
            m_speed[headSlot] = speed;
            m_motionMask |= headBit;
            // A stroke can begin on a refresh too: a park shorter than the
            // interval but past the hold lands in the same slot.
            if (strokeStart) {
                m_strokeStartMask |= headBit;
            }
            m_blendValidMask &= ~headBit;
            m_filteredSpeedDirty = true;
            accept(speed);
            return;
        }
        if (!moved) {
            // The interval has passed with the pointer still. The slot lands
            // (the ring's minimum sampling rate is what gives a slow drag a
            // line to draw from) but it is not motion: the idle clock keeps
            // running, the pairing stays put and the filter skips it, so a
            // resting pointer reads the same on the preview, which feeds
            // every tick, as on the compositor, which feeds nothing.
            m_head = (m_head + 1) & (kCapacity - 1);
            const auto slot = static_cast<size_t>(m_head);
            const uint32_t bit = uint32_t{1} << static_cast<unsigned>(m_head);
            m_posX[slot] = devicePx.x();
            m_posY[slot] = devicePx.y();
            m_timeMs[slot] = nowMs;
            m_anchorMs[slot] = nowMs;
            m_speed[slot] = 0.0;
            m_motionMask &= ~bit;
            m_strokeStartMask &= ~bit;
            m_blendValidMask &= ~bit;
            m_count = std::min(m_count + 1, kCapacity);
            m_filteredSpeedDirty = true;
            return;
        }
    }
    const double speed = scoreSpeed();
    m_head = m_count > 0 ? ((m_head + 1) & (kCapacity - 1)) : 0;
    const auto slot = static_cast<size_t>(m_head);
    const uint32_t bit = uint32_t{1} << static_cast<unsigned>(m_head);
    m_posX[slot] = devicePx.x();
    m_posY[slot] = devicePx.y();
    m_timeMs[slot] = nowMs;
    m_anchorMs[slot] = nowMs;
    m_speed[slot] = speed;
    m_motionMask |= bit;
    if (strokeStart) {
        m_strokeStartMask |= bit;
    } else {
        m_strokeStartMask &= ~bit;
    }
    m_blendValidMask &= ~bit;
    m_count = std::min(m_count + 1, kCapacity);
    m_filteredSpeedDirty = true;
    accept(speed);
}

void PointerHistory::acceptEvent(const QPointF& devicePx, qint64 nowMs, double speed, bool hasPrev,
                                 const QPointF& prevPos, qint64 prevMs) noexcept
{
    m_hasPrevEvent = hasPrev;
    m_prevEventPos = prevPos;
    m_prevEventMs = prevMs;
    m_lastEventPos = devicePx;
    m_lastEventMs = nowMs;
    m_lastEventSpeed = speed;
    m_lastMotionMs = nowMs;
    m_hasMotion = true;
}

double PointerHistory::filteredSpeed() const
{
    if (!m_filteredSpeedDirty) {
        return m_cachedFilteredSpeed;
    }
    m_filteredSpeedDirty = false;
    if (m_motionMask == 0 || m_count <= 0) {
        m_cachedFilteredSpeed = 0.0;
        return 0.0;
    }
    // The newest MOTION sample: slots appended while the pointer rested sit
    // in front of it and are skipped, so a rest neither decays nor resets
    // the figure on either host.
    int newest = 0;
    while (newest < m_count) {
        const int slot = slotAt(newest);
        if ((m_motionMask & (uint32_t{1} << static_cast<unsigned>(slot))) != 0) {
            break;
        }
        ++newest;
    }
    if (newest >= m_count) {
        m_cachedFilteredSpeed = 0.0;
        return 0.0;
    }
    // Back to the stroke's start, marked at the event that followed a park.
    int oldest = newest;
    for (int i = newest; i < m_count; ++i) {
        const int slot = slotAt(i);
        const uint32_t bit = uint32_t{1} << static_cast<unsigned>(slot);
        if ((m_motionMask & bit) == 0) {
            continue;
        }
        oldest = i;
        if ((m_strokeStartMask & bit) != 0) {
            break;
        }
    }
    // The stroke's first sample is scored 0 at the event that started the
    // stroke, so an unscored start is the boundary but not the seed.
    int seed = oldest;
    const int oldestSlot = slotAt(seed);
    const uint32_t oldestBit = uint32_t{1} << static_cast<unsigned>(oldestSlot);
    if (seed > newest && (m_strokeStartMask & oldestBit) != 0 && m_speed[static_cast<size_t>(oldestSlot)] <= 0.0) {
        for (int i = seed - 1; i >= newest; --i) {
            const int slot = slotAt(i);
            if ((m_motionMask & (uint32_t{1} << static_cast<unsigned>(slot))) != 0) {
                seed = i;
                break;
            }
        }
    }
    // An exponential filter with a TIME constant, seeded from that sample
    // rather than 0 so a short stroke is not biased toward standing still.
    // Each slot caches its blend factor once computed against its unchanging
    // preceding motion slot, so steady motion costs at most one std::exp().
    const auto seedSlot = static_cast<size_t>(slotAt(seed));
    double filtered = m_speed[seedSlot];
    qint64 prevMs = m_timeMs[seedSlot];
    for (int i = seed - 1; i >= newest; --i) {
        const int slot = slotAt(i);
        const uint32_t bit = uint32_t{1} << static_cast<unsigned>(slot);
        if ((m_motionMask & bit) == 0) {
            continue;
        }
        const auto s = static_cast<size_t>(slot);
        double a = 0.0;
        if ((m_blendValidMask & bit) != 0) {
            a = m_blendA[s];
        } else {
            const double dt = std::max(secondsBetween(m_timeMs[s], prevMs), 0.0);
            a = 1.0 - std::exp(-dt / kSpeedFilterTauSeconds);
            m_blendA[s] = a;
            m_blendValidMask |= bit;
        }
        filtered = filtered * (1.0 - a) + m_speed[s] * a;
        prevMs = m_timeMs[s];
    }
    m_cachedFilteredSpeed = std::max(filtered, 0.0);
    return m_cachedFilteredSpeed;
}

void PointerHistory::seedPosition(const QPointF& devicePx, qint64 nowMs)
{
    if (!std::isfinite(devicePx.x()) || !std::isfinite(devicePx.y())) {
        return;
    }
    if (m_count > 0) {
        return;
    }
    // A position without motion: the slot lands so the first live frame has
    // a pointer to hand out, but the idle clock, the pairing and the filter
    // are untouched, exactly as a rest slot appended by a host that feeds
    // every tick. Seeding through notePointer would have made a click after
    // a reset count as a move on the compositor alone.
    m_head = 0;
    m_posX[0] = devicePx.x();
    m_posY[0] = devicePx.y();
    m_timeMs[0] = nowMs;
    m_anchorMs[0] = nowMs;
    m_speed[0] = 0.0;
    m_motionMask = 0;
    m_strokeStartMask = 0;
    m_blendValidMask = 0;
    m_cachedFilteredSpeed = 0.0;
    m_filteredSpeedDirty = false;
    m_count = 1;
}

void PointerHistory::noteButtons(Qt::MouseButtons now, Qt::MouseButtons before, const QPointF& devicePx, qint64 nowMs)
{
    const Qt::MouseButton pressed = firstOf(now & ~before);
    if (pressed != Qt::NoButton) {
        m_pressPos = devicePx;
        m_pressMs = nowMs;
        m_pressButton = buttonCode(pressed);
        // Each press is a new event: a new seed, for every pass that sees it.
        m_pressSeed = drawSeed();
        m_hasPress = true;
    }
    const Qt::MouseButton released = firstOf(before & ~now);
    if (released != Qt::NoButton) {
        m_releasePos = devicePx;
        m_releaseMs = nowMs;
        m_releaseButton = buttonCode(released);
        m_releaseSeed = drawSeed();
        m_hasRelease = true;
    }
    m_buttonsMask = buttonsMask(now);
}

PointerFrameState PointerHistory::frameState(qint64 nowMs, double scale) const
{
    PointerFrameState s;
    s.scale = scale;
    s.buttons = m_buttonsMask;
    s.filteredSpeed = filteredSpeed();

    // Strict `<` on the hold, like every other window here (see the header's
    // sampling contract). Read over the last two accepted events, the pairing
    // notePointer scored the head's speed from, so the two agree; a pair
    // recorded as speed 0 must not become a velocity here.
    if (m_hasPrevEvent && nowMs - m_lastEventMs < kVelocityHoldMs) {
        const qint64 pairGapMs = m_lastEventMs - m_prevEventMs;
        if (pairGapMs > 0 && pairGapMs < kVelocityHoldMs) {
            const double dt = std::max(secondsBetween(m_lastEventMs, m_prevEventMs), kVelocityMinDtSeconds);
            s.velocity = QVector2D(static_cast<float>((m_lastEventPos.x() - m_prevEventPos.x()) / dt),
                                   static_cast<float>((m_lastEventPos.y() - m_prevEventPos.y()) / dt));
        }
    }

    if (m_hasPress) {
        s.pressPos = m_pressPos;
        s.pressSecondsSince = std::max(0.0, secondsBetween(nowMs, m_pressMs));
        s.pressButton = m_pressButton;
        s.pressSeed = m_pressSeed;
    }
    if (m_hasRelease) {
        s.releasePos = m_releasePos;
        s.releaseSecondsSince = std::max(0.0, secondsBetween(nowMs, m_releaseMs));
        s.releaseButton = m_releaseButton;
        s.releaseSeed = m_releaseSeed;
    }
    if (m_hasMotion) {
        s.idleSeconds = std::max(0.0, secondsBetween(nowMs, m_lastMotionMs));
    }

    // Filled in place: the frame state's storage is fixed at the contract
    // capacity, which the ring never exceeds, so no allocation per frame.
    s.trailCount = m_count;
    for (int i = 0; i < m_count; ++i) {
        const auto slot = static_cast<size_t>(slotAt(i));
        s.trail[static_cast<size_t>(i)] =
            QVector4D(static_cast<float>(m_posX[slot]), static_cast<float>(m_posY[slot]),
                      static_cast<float>(std::max(0.0, secondsBetween(nowMs, m_timeMs[slot]))),
                      static_cast<float>(m_speed[slot]));
    }
    return s;
}

bool PointerHistory::isLive(qint64 nowMs, double trailSeconds) const
{
    const auto young = [&](bool has, qint64 atMs) {
        return has && secondsBetween(nowMs, atMs) < trailSeconds;
    };
    return young(m_hasMotion, m_lastMotionMs) || young(m_hasPress, m_pressMs) || young(m_hasRelease, m_releaseMs);
}

QRectF PointerHistory::damageRect(double reachDevicePx, qint64 nowMs, double trailSeconds) const
{
    if (!isLive(nowMs, trailSeconds)) {
        return {};
    }
    bool any = false;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    const auto includeXY = [&](double x, double y) {
        if (!any) {
            minX = maxX = x;
            minY = maxY = y;
            any = true;
            return;
        }
        minX = std::min(minX, x);
        minY = std::min(minY, y);
        maxX = std::max(maxX, x);
        maxY = std::max(maxY, y);
    };
    std::array<double, kCapacity> liveX{};
    std::array<double, kCapacity> liveY{};
    int liveCount = 0;
    for (int i = 0; i < m_count; ++i) {
        const auto slot = static_cast<size_t>(slotAt(i));
        if (secondsBetween(nowMs, m_timeMs[slot]) < trailSeconds) {
            const double x = m_posX[slot];
            const double y = m_posY[slot];
            includeXY(x, y);
            liveX[static_cast<size_t>(liveCount)] = x;
            liveY[static_cast<size_t>(liveCount)] = y;
            ++liveCount;
        }
    }
    if (m_hasPress && secondsBetween(nowMs, m_pressMs) < trailSeconds) {
        includeXY(m_pressPos.x(), m_pressPos.y());
    }
    if (m_hasRelease && secondsBetween(nowMs, m_releaseMs) < trailSeconds) {
        includeXY(m_releasePos.x(), m_releasePos.y());
    }
    if (!any) {
        // Defensive only: isLive() above means the newest sample, the press
        // or the release is inside the window, and each of those is included
        // by the tests above, so this cannot be reached.
        return {};
    }
    // Path packs stroke a Catmull-Rom curve through 3-point smoothed samples.
    // That curve bulges past the chord box by at most tension / 3 of the widest
    // 5-sample span. Match pointerCurveBulge in pointer_lib.glsl across indices
    // up to i + 4. Track squared distances inside the loop and apply std::sqrt
    // once after the loop.
    double widestSpanSq = 0.0;
    for (int i = 0; i < liveCount; ++i) {
        const double ix = liveX[static_cast<size_t>(i)];
        const double iy = liveY[static_cast<size_t>(i)];
        const int last = std::min(i + 4, liveCount - 1);
        for (int j = i + 1; j <= last; ++j) {
            const double dx = liveX[static_cast<size_t>(j)] - ix;
            const double dy = liveY[static_cast<size_t>(j)] - iy;
            widestSpanSq = std::max(widestSpanSq, dx * dx + dy * dy);
        }
    }
    const double widestSpan = std::sqrt(widestSpanSq);
    const double curveAllowance = PointerShaderContract::kPointerCurveTension * (1.0 / 3.0) * widestSpan;
    const double r = std::max(0.0, reachDevicePx) + curveAllowance;
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY)).adjusted(-r, -r, r, r);
}

void PointerHistory::reset()
{
    // Keep m_trailSeconds, m_sampleIntervalMs, and m_seedGenerator intact
    // because they are host configuration, not pointer state.
    m_motionMask = 0;
    m_strokeStartMask = 0;
    m_blendValidMask = 0;
    m_cachedFilteredSpeed = 0.0;
    m_filteredSpeedDirty = false;
    m_head = 0;
    m_count = 0;

    m_lastMotionMs = 0;
    m_hasMotion = false;

    m_lastEventPos = QPointF();
    m_lastEventMs = 0;
    m_lastEventSpeed = 0.0;
    m_prevEventPos = QPointF();
    m_prevEventMs = 0;
    m_hasPrevEvent = false;

    m_pressPos = QPointF();
    m_pressMs = 0;
    m_pressButton = 0;
    m_pressSeed = 0.0f;
    m_hasPress = false;

    m_releasePos = QPointF();
    m_releaseMs = 0;
    m_releaseButton = 0;
    m_releaseSeed = 0.0f;
    m_hasRelease = false;

    m_buttonsMask = 0;
}

void PointerHistory::setSeedGenerator(quint32 seed)
{
    m_seedGenerator.emplace(seed);
}

float PointerHistory::drawSeed()
{
    return m_seedGenerator ? PhosphorShaders::drawLegSeed(*m_seedGenerator) : PhosphorShaders::drawLegSeed();
}

} // namespace PhosphorPointerShaders
