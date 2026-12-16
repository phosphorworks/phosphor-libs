// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorAnimation/AnimatedValue.h>
#include <PhosphorAnimation/Curve.h>
#include <PhosphorAnimation/IMotionClock.h>
#include <PhosphorAnimation/MotionSpec.h>
#include <PhosphorAnimation/Profile.h>
#include <PhosphorAnimation/RetargetPolicy.h>
#include <PhosphorAnimation/SnapPolicy.h>
#include <PhosphorAnimation/phosphoranimationcore_export.h>

#include <QMarginsF>
#include <QRectF>
#include <QVarLengthArray>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace PhosphorAnimation {

/**
 * @brief Outcome of `AnimationController::startAnimation`.
 *
 * Bool overloads collapse every non-`Accepted` outcome into `false`.
 * callers that need to distinguish configuration errors from a
 * legitimate skip (sub-threshold motion, degenerate target) should
 * use `startAnimationWithResult` and switch on this enum.
 */
enum class StartResult {
    Accepted, ///< Animation stored, `onAnimationStarted` fired.
    /// Animation was accepted and `onAnimationReplaced` fired on the
    /// displaced entry, but a re-entrant callback inside the replace
    /// hook (`removeAnimation(handle)` / `clear()` / direct erase)
    /// retired the new entry before `onAnimationStarted` could fire.
    /// Callers doing started/terminated accounting must treat this as
    /// both a replace event AND a silent retire, no started event
    /// fires, no terminating event will fire (the entry is already
    /// gone). Distinct from `Accepted` so that exact event-count
    /// invariants remain checkable without inspecting hook ordering.
    /// Rare. Emitted only when a subclass hook mutates the controller
    /// during `onAnimationReplaced`.
    AcceptedThenRemoved,
    Disabled, ///< Controller `isEnabled()` returned false.
    NoClock, ///< `clockForHandle(handle)` resolved to null.
    HandleInvalid, ///< `isHandleValid(handle)` returned false.
    PolicyRejected, ///< `SnapPolicy` rejected (below threshold or degenerate).
    /// Defensive fallback. `AnimatedValue::start()` rejected because
    /// `from ≈ to` by `Interpolate<T>::distance`, OR because the per-type
    /// `isFinite` gate rejected a non-finite endpoint. Unreachable via the
    /// standard snap path, `SnapPolicy::createSnapSpec` filters the
    /// degenerate + non-finite cases before `AnimatedValue::start` sees
    /// them, but non-snap consumers that bypass `SnapPolicy` and call
    /// `AnimationController::startAnimation` directly can land here.
    ///
    /// Side effect: when an existing animation is in flight on the same
    /// handle at the moment this outcome is produced, the controller
    /// fires `onAnimationReplaced` on the displaced entry and erases it.
    /// The started/terminating event counts stay balanced even though
    /// no new animation is installed. Callers comparing an exact
    /// `Accepted`/terminating count must account for this: `NoMotion`
    /// with a pre-existing entry is a net `replaced` without a `started`.
    NoMotion,
};

/**
 * @brief Outcome of `AnimationController::retarget`.
 *
 * As with `StartResult`, bool overloads collapse non-`Accepted`
 * outcomes into `false`. `DegenerateReap` is a terminating event.
 * The handle is erased and `onAnimationComplete` fires during the
 * `retarget` call, so a caller seeing `false` cannot assume an
 * animation still exists. Switch on this enum when the distinction
 * matters (e.g. Event-count invariants in telemetry).
 */
enum class RetargetResult {
    Accepted, ///< New segment installed, `onAnimationRetargeted` fired.
    UnknownHandle, ///< No animation exists for this handle.
    Disabled, ///< Controller `isEnabled()` returned false.
    HandleInvalid, ///< `isHandleValid(handle)` returned false.
    InvalidTarget, ///< Target rectangle contains non-finite coordinates or dimensions.
    DegenerateReap, ///< New segment degenerate. Entry reaped, `onAnimationComplete` fired.
    InternalError, ///< AnimatedValue rejected retarget without marking complete.
                   ///< The animation is left in place untouched. Callers may
                   ///< remove and restart it from a known state.
};

/**
 * @brief Compositor-agnostic per-window snap-animation controller.
 *
 * Manages per-handle `AnimatedValue<QRectF>` entries in a paged
 * generational slot pool with a flat open-addressed lookup table and
 * dense active index list, a `Profile` (curve
 * and duration), a minimum-distance skip threshold, and a non-owning
 * `IMotionClock*`. Subclasses bind @c Handle to their compositor window
 * handle type and override the virtual hooks to integrate with their
 * paint loop.
 *
 * ## Virtual hooks
 *
 * - @ref onAnimationStarted: fired when @ref startAnimation accepts.
 * - @ref onAnimationComplete: fired when an animation completes.
 * - @ref onAnimationReplaced: in-flight animation displaced by a new start.
 * - @ref onAnimationRetargeted: in-flight animation redirected (non-terminal).
 * - @ref onAnimationReaped: batch-reaped via @ref reapAnimationsForClock or @ref reapAllAnimations.
 * - @ref onAnimationAbandoned: dropped mid-tick when `isHandleValid` flips false.
 * - @ref onRepaintNeeded: fired with a bounds rect for damage.
 * - @ref isHandleValid: reject stale handles.
 * - @ref expandedPadding: compositor-specific shadow or decoration margin.
 *
 * ## Lifecycle events
 *
 * Every accepted `startAnimation` produces one terminating event:
 * - @ref onAnimationComplete: natural termination.
 * - @ref onAnimationReplaced: displaced by a second `startAnimation` on the same handle.
 * - @ref onAnimationReaped: dropped by @ref reapAnimationsForClock or @ref reapAllAnimations.
 * - @ref onAnimationAbandoned: reaped inside @ref advanceAnimations when @ref isHandleValid returns false.
 * - Silent removal via @ref removeAnimation or @ref clear fires no hook.
 * `onAnimationRetargeted` is non-terminal and keeps ticking toward the new target.
 *
 * ## Re-entrancy contract
 *
 * Completion hooks may call back into the controller (`startAnimation`,
 * `retarget`, `removeAnimation`, `clear`). The entry for a completing
 * handle is erased before the hook fires, and handles are snapshotted
 * before iteration so map mutation cannot invalidate the loop.
 *
 * ## Thread safety
 *
 * GUI-thread only. Matches `IMotionClock` and `AnimatedValue<T>`.
 */
template<typename Handle>
class AnimationController
{
public:
    AnimationController() = default;
    virtual ~AnimationController() = default;

    AnimationController(const AnimationController&) = delete;
    AnimationController& operator=(const AnimationController&) = delete;

    // ─────── Configuration ───────

    /// The clock that drives every animation started by this controller.
    /// Non-owning. Outlives the controller. Must be set before
    /// @ref startAnimation, otherwise the call is rejected.
    void setClock(IMotionClock* clock)
    {
        m_clock = clock;
    }
    IMotionClock* clock() const
    {
        return m_clock;
    }

    void setEnabled(bool enabled)
    {
        m_enabled = enabled;
    }
    bool isEnabled() const
    {
        return m_enabled;
    }

    /// Profile bundling curve + duration + minDistance (and any future
    /// orchestration fields). Applied to new animations only. In-flight
    /// animations keep their own MotionSpec copy and are unaffected by
    /// subsequent profile swaps, matches controller contract
    /// (config-reload immutability).
    ///
    /// `profile.duration` and `profile.minDistance` are clamped to
    /// `[0, kMaxDurationMs]` and `[0, kMaxMinDistancePx]` respectively
    /// in the stored copy, same guards as `setDuration()` /
    /// `setMinDistance()`, applied centrally so callers going through
    /// the profile path cannot bypass them. A settings UI writing a
    /// pathological value (e.g., 60 000 ms duration) through
    /// `setProfile` still lands safely.
    ///
    /// `profile.minDistance` is the single source of truth for the
    /// snap-skip threshold, both `setMinDistance()` and `setProfile()`
    /// write through to the same field. `SnapPolicy::createSnapSpec`
    /// reads `profile.effectiveMinDistance()` at animation-start time.
    void setProfile(const Profile& profile)
    {
        m_profile = profile;
        clampProfile(m_profile);
    }
    const Profile& profile() const
    {
        return m_profile;
    }

    /// Convenience setter, equivalent to modifying `profile().curve`.
    /// Kept for call-site ergonomics (the controller consumers update the
    /// curve independently of duration via a dedicated settings
    /// callback).
    void setCurve(std::shared_ptr<const Curve> curve)
    {
        m_profile.curve = std::move(curve);
    }
    std::shared_ptr<const Curve> curve() const
    {
        return m_profile.curve;
    }

    /// Upper bound on duration clamp in `setDuration`. 10 s is already
    /// far outside any reasonable snap-animation range, the clamp
    /// exists to keep a mis-configured settings UI from stalling the
    /// controller with, e.g., 60 s values.
    static constexpr qreal kMaxDurationMs = 10000.0;

    /// Upper bound on minimum-distance clamp in `setMinDistance`. Same
    /// rationale as `kMaxDurationMs`, protects against pathological
    /// settings inputs, not a physical limit.
    static constexpr int kMaxMinDistancePx = 10000;

    /// Convenience setter, equivalent to modifying `profile().duration`.
    /// Clamps to `[0, kMaxDurationMs]` ms (same range as the controller) via
    /// the shared `clampProfile` helper.
    void setDuration(qreal ms)
    {
        m_profile.duration = ms;
        clampProfile(m_profile);
    }
    qreal duration() const
    {
        return m_profile.effectiveDuration();
    }

    /// Minimum translate distance (in px) before a transition is worth
    /// animating. Clamped to `[0, kMaxMinDistancePx]`. Callers wanting a
    /// tighter clamp apply it themselves.
    ///
    /// Convenience setter, equivalent to modifying
    /// `profile().minDistance`. Both paths mutate the same underlying
    /// field on `m_profile`, so a settings UI can use either entry
    /// point interchangeably.
    void setMinDistance(int pixels)
    {
        m_profile.minDistance = pixels;
        clampProfile(m_profile);
    }
    int minDistance() const
    {
        return m_profile.effectiveMinDistance();
    }

    /// Default retarget policy stamped into every new animation's
    /// `MotionSpec::retargetPolicy`. The two-argument `retarget(handle,
    /// newFrame)` overloads read the stamped value back out per
    /// animation, so a settings UI that wants drag-through-zones to
    /// feel like a reset-on-retarget (rather than velocity-preserved
    /// redirection) sets this once and every subsequent start +
    /// policy-less retarget honor it.
    ///
    /// In-flight animations keep their own captured MotionSpec copy
    /// and are unaffected by a subsequent policy swap, matches the
    /// config-reload immutability contract on `setProfile`.
    ///
    /// `PreserveVelocity` (the default) carries the world-space rate
    /// across the retarget boundary on stateful curves and degrades
    /// to position-continuous on stateless curves.
    void setRetargetPolicy(RetargetPolicy policy)
    {
        m_retargetPolicy = policy;
    }
    RetargetPolicy retargetPolicy() const
    {
        return m_retargetPolicy;
    }

    // ─────── Lifecycle ───────

    bool hasActiveAnimations() const
    {
        return !m_denseActive.empty();
    }

    bool hasAnimation(Handle handle) const
    {
        return findSlotIndex(handle) != kInvalidIndex;
    }

    /// Return true when any active animation's padded bounds intersect @p region.
    bool hasAnimationsIntersecting(const QRectF& region) const
    {
        if (!region.isValid()) {
            return false;
        }
        for (const std::uint32_t slotIdx : m_denseActive) {
            const Slot& slot = slotAt(slotIdx);
            const QRectF bounds = slot.anim.bounds().marginsAdded(expandedPadding(slot.handle, slot.anim));
            if (bounds.isValid() && bounds.intersects(region)) {
                return true;
            }
        }
        return false;
    }

    /// Return true when any active animation handle satisfies @p pred.
    template<typename Pred>
    bool hasAnimationMatching(Pred&& pred) const
    {
        for (const std::uint32_t slotIdx : m_denseActive) {
            if (pred(slotAt(slotIdx).handle)) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Start an animation from @p oldFrame to @p newFrame.
     *
     * Returns `false` when any of the rejection paths enumerated in
     * @ref StartResult trigger. Use @ref startAnimationWithResult if
     * the caller needs to distinguish configuration errors from a
     * legitimate policy skip.
     *
     * Re-calling for a handle that already has an in-flight motion
     * replaces it: the displaced animation fires
     * @ref onAnimationReplaced and is dropped without firing
     * @ref onAnimationComplete (it was not naturally completed), then
     * @ref onAnimationStarted fires for the new segment. Adapters that
     * want visual continuity across the boundary should call
     * @ref retarget instead. `startAnimation`'s replace semantics jump
     * visually from the in-flight value to the new `oldFrame`.
     *
     * Otherwise the animation is stored, @ref onAnimationStarted is
     * fired, and the function returns `true`.
     *
     * When @p profileOverride is non-null, it replaces `m_profile` whole for
     * this animation only (clamped through `clampProfile`). Callers overriding
     * individual fields start from a copy of `profile()`.
     */
    bool startAnimation(Handle handle, const QRectF& oldFrame, const QRectF& newFrame,
                        const Profile* profileOverride = nullptr)
    {
        // Accept both success codes: Accepted is the normal path.
        // AcceptedThenRemoved means the animation was installed but
        // retired by a re-entrant replace-hook before onAnimationStarted
        // could fire. Both represent "controller accepted the start
        // request". The distinction only matters to callers doing
        // exact event-count accounting via `startAnimationWithResult`.
        const StartResult r = startAnimationWithResult(handle, oldFrame, newFrame, profileOverride);
        return r == StartResult::Accepted || r == StartResult::AcceptedThenRemoved;
    }

    /**
     * @brief Enum-returning companion to @ref startAnimation.
     *
     * Same semantics. Distinguishes configuration errors (Disabled /
     * NoClock / HandleInvalid) from legitimate policy skips
     * (PolicyRejected / NoMotion). Callers that need to surface
     * diagnostics to users or event counters use this overload.
     *
     * When @p profileOverride is non-null, it replaces `m_profile` whole for
     * this animation only (clamped through `clampProfile`). Callers overriding
     * individual fields start from a copy of `profile()`.
     */
    StartResult startAnimationWithResult(Handle handle, const QRectF& oldFrame, const QRectF& newFrame,
                                         const Profile* profileOverride = nullptr)
    {
        if (!m_enabled) {
            return StartResult::Disabled;
        }
        if (!isHandleValid(handle)) {
            return StartResult::HandleInvalid;
        }

        IMotionClock* clock = clockForHandle(handle);
        if (!clock) {
            return StartResult::NoClock;
        }

        SnapPolicy::SnapParams params;
        if (profileOverride) {
            params.profile = *profileOverride;
            clampProfile(params.profile);
        } else {
            params.profile = m_profile;
        }
        params.retargetPolicy = m_retargetPolicy;
        // minDistance rides on the profile, SnapPolicy reads
        // params.profile.effectiveMinDistance(). See setMinDistance /
        // setProfile, both funnel into m_profile.minDistance.
        auto spec = SnapPolicy::createSnapSpec(oldFrame, newFrame, params, clock);
        if (!spec) {
            return StartResult::PolicyRejected;
        }
        if (const std::optional<int> maxLifetime = resolveMaxLifetimeMs(spec->profile);
            maxLifetime.has_value() && *maxLifetime > 0) {
            spec->maxLifetimeMs = *maxLifetime;
        }

        AnimatedValue<QRectF> anim;
        if (!anim.start(oldFrame, newFrame, *spec)) {
            // NoMotion on a handle that already has an in-flight animation:
            // emit onAnimationReplaced for the displaced entry before returning.
            if (const std::uint32_t existingIdx = findSlotIndex(handle); existingIdx != kInvalidIndex) {
                AnimatedValue<QRectF> displaced = std::move(slotAt(existingIdx).anim);
                releaseSlot(existingIdx);
                onAnimationReplaced(handle, displaced);
            }
            return StartResult::NoMotion;
        }

        if (const std::uint32_t existingIdx = findSlotIndex(handle); existingIdx != kInvalidIndex) {
            const std::uint64_t myGen = m_nextGeneration++;
            Slot& slot = slotAt(existingIdx);
            AnimatedValue<QRectF> displaced = std::move(slot.anim);
            slot.anim = std::move(anim);
            slot.generation = myGen;
            onAnimationReplaced(handle, displaced);
            // Paged slots have stable addresses, so direct generation check
            // detects re-entrant removal or replacement without hashing.
            const Slot& checkSlot = slotAt(existingIdx);
            if (checkSlot.alive && checkSlot.generation == myGen) {
                onAnimationStarted(handle, checkSlot.anim);
                return StartResult::Accepted;
            }
            return StartResult::AcceptedThenRemoved;
        }

        const std::uint64_t myGen = m_nextGeneration++;
        const std::uint32_t slotIdx = acquireSlot(handle, std::move(anim), myGen);
        onAnimationStarted(handle, slotAt(slotIdx).anim);
        return StartResult::Accepted;
    }

    /**
     * @brief Redirect an in-flight animation to a new target.
     *
     * Preserves the visible value (new segment starts from current
     * value) and reshapes state per @p policy. Returns `false` when
     * any of the rejection paths enumerated in @ref RetargetResult
     * trigger, use @ref retargetWithResult if the caller needs to
     * distinguish them.
     *
     * `PreserveVelocity` on a stateful curve (Spring) carries the
     * world-space rate of change across the retarget boundary.
     * On a stateless curve (Easing) it degrades to `PreservePosition`
     * with a debug log (no physical velocity exists to preserve).
     *
     * Fires @ref onAnimationRetargeted on success so adapters that
     * latch per-segment state (damage annotation, telemetry) can
     * observe the new segment without conflating it with a fresh
     * `startAnimation` call.
     *
     * Gated by `isEnabled()` and `isHandleValid(handle)` for symmetry
     * with `startAnimation`. Disabling the controller mid-animation
     * blocks further redirects until re-enabled (the existing
     * animation still progresses to completion on the clock's own
     * ticks, use `removeAnimation(handle)` to force termination).
     */
    bool retarget(Handle handle, const QRectF& newFrame, RetargetPolicy policy)
    {
        return retargetWithResult(handle, newFrame, policy) == RetargetResult::Accepted;
    }

    /**
     * @brief Redirect using the per-animation stored retarget policy.
     *
     * Reads `animationFor(handle)->spec().retargetPolicy` (stamped by
     * `startAnimation` from the controller's `retargetPolicy()`) and
     * forwards to the three-argument overload. Callers that want
     * drag-through-zones to feel like a reset-on-retarget set
     * `setRetargetPolicy(ResetVelocity)` once at configure-time rather
     * than passing the enum at every call site.
     *
     * Falls through to the controller's current default
     * `retargetPolicy()` when the handle is unknown, the call still
     * fails with `RetargetResult::UnknownHandle`, but the forwarded
     * policy avoids a second branch in the dispatcher.
     */
    bool retarget(Handle handle, const QRectF& newFrame)
    {
        return retargetWithResult(handle, newFrame) == RetargetResult::Accepted;
    }

    /**
     * @brief Enum-returning companion to @ref retarget.
     *
     * Returns `RetargetResult::DegenerateReap` when the redirect
     * collapsed the animation, in that case `hasAnimation(handle)`
     * is false on return and `onAnimationComplete` has already fired,
     * so the caller must NOT treat this as a "start over" signal
     * (that's a double-completion).
     */
    RetargetResult retargetWithResult(Handle handle, const QRectF& newFrame, RetargetPolicy policy)
    {
        if (!m_enabled) {
            return RetargetResult::Disabled;
        }
        if (!isHandleValid(handle)) {
            return RetargetResult::HandleInvalid;
        }
        if (!Interpolate<QRectF>::isFinite(newFrame)) {
            return RetargetResult::InvalidTarget;
        }
        const std::uint32_t slotIdx = findSlotIndex(handle);
        if (slotIdx == kInvalidIndex) {
            return RetargetResult::UnknownHandle;
        }
        Slot& slot = slotAt(slotIdx);
        // Snapshot displaced bounds before retarget() overwrites m_from.
        const QMarginsF preservedPadding = expandedPadding(handle, slot.anim);
        const QRectF preservedBounds = slot.anim.bounds().marginsAdded(preservedPadding);
        const bool accepted = slot.anim.retarget(newFrame, policy);
        if (accepted) {
            onAnimationRetargeted(handle, slot.anim);
            return RetargetResult::Accepted;
        }

        if (slot.anim.isComplete()) {
            const QMarginsF padding = expandedPadding(handle, slot.anim);
            const QRectF postBounds = slot.anim.bounds().marginsAdded(padding);
            const QRectF bounds = preservedBounds.isValid() ? preservedBounds.united(postBounds) : postBounds;
            AnimatedValue<QRectF> finished = std::move(slot.anim);
            releaseSlot(slotIdx);
            onAnimationComplete(handle, finished);
            if (bounds.isValid()) {
                onRepaintNeeded(handle, bounds);
            }
            return RetargetResult::DegenerateReap;
        }
        // Pathological: AnimatedValue rejected without marking complete
        // (no stored spec, should not happen via controller path since
        // startAnimation always installs a spec). Distinct from
        // UnknownHandle so callers can tell "I passed a handle that
        // never existed" from "the controller's internal state is
        // inconsistent". The animation entry is left in place untouched.
        // a subsequent removeAnimation + startAnimation from the caller
        // restores a known good state.
        //
        // Q_ASSERT in debug builds so future regressions that make this
        // branch reachable through the controller surface fail loudly.
        // Release builds still return InternalError so production
        // callers can recover gracefully rather than crashing.
        Q_ASSERT_X(false, "AnimationController::retargetWithResult",
                   "AnimatedValue rejected retarget without marking complete, spec was never installed");
        return RetargetResult::InternalError;
    }

    /**
     * @brief Policy-less overload that reads the per-animation stored
     *        `MotionSpec::retargetPolicy`.
     *
     * `startAnimation` stamps `m_retargetPolicy` into the spec, so the
     * default path is "controller-configured default". Callers that
     * need a per-call policy override pass it to the three-argument
     * overload directly. Symmetry with `AnimatedValue<T>::retarget(newTo)`
     * which uses `m_spec.retargetPolicy` for the same reason.
     */
    RetargetResult retargetWithResult(Handle handle, const QRectF& newFrame)
    {
        // Guards run here (not deferred to the forwarded call) so the
        // unknown-handle branch does not need a synthetic "fallback
        // policy" sentinel. Early-exit ordering matches the three-arg
        // overload: Disabled → HandleInvalid → UnknownHandle → dispatch.
        if (!m_enabled) {
            return RetargetResult::Disabled;
        }
        if (!isHandleValid(handle)) {
            return RetargetResult::HandleInvalid;
        }
        if (!Interpolate<QRectF>::isFinite(newFrame)) {
            return RetargetResult::InvalidTarget;
        }
        const std::uint32_t slotIdx = findSlotIndex(handle);
        if (slotIdx == kInvalidIndex) {
            return RetargetResult::UnknownHandle;
        }
        return retargetWithResult(handle, newFrame, slotAt(slotIdx).anim.spec().retargetPolicy);
    }

    void removeAnimation(Handle handle)
    {
        if (const std::uint32_t slotIdx = findSlotIndex(handle); slotIdx != kInvalidIndex) {
            releaseSlot(slotIdx);
        }
    }

    void clear()
    {
        for (const std::uint32_t slotIdx : m_denseActive) {
            Slot& slot = slotAt(slotIdx);
            slot.alive = false;
            slot.densePos = kInvalidIndex;
            slot.anim = {};
            slot.handle = Handle{};
            m_freeSlots.push_back(slotIdx);
        }
        m_denseActive.clear();
        for (LookupBucket& bucket : m_lookup) {
            if (bucket.occupied) {
                bucket.occupied = false;
                bucket.slotIdx = kInvalidIndex;
                bucket.handle = Handle{};
            }
        }
    }

    /**
     * @brief Reap every animation whose MotionSpec captured @p clock.
     *
     * Intended for compositor-output teardown: when an output
     * disconnects, its `IMotionClock` is about to be destroyed, every
     * animation routing `dt` through that clock must be reaped first or
     * the next `advanceAnimations()` tick reads through a dangling
     * pointer.
     *
     * Fires @ref onAnimationReaped for each removed entry so consumers
     * that maintain per-animation accounting (telemetry counters,
     * damage-region accumulators, UX "window X snapped to zone Y"
     * tooltips) can balance their started-vs-terminated event counts
     * without special-casing output teardown. The hook is distinct from
     * `onAnimationComplete` / `onAnimationReplaced` so adapters can
     * opt-in to batch cancellation notifications without treating them
     * as natural completions.
     *
     * Each `onAnimationReaped` is followed by `onRepaintNeeded(handle,
     * bounds)` with the reaped animation's full path bounds (including
     * overshoot + `expandedPadding`), symmetric with the natural-
     * completion and degenerate-retarget paths. Without this follow-up
     * an adapter's last-painted frame may leave interpolated pixels
     * on-screen after the animation is reaped: `applyTransform` stops
     * running on the next paint (no animation left), but the
     * compositor has no reason to invalidate the stale region unless
     * told. The default hook is a no-op, so adapters that don't care
     * about damage-on-reap (headless telemetry, tests) pay nothing.
     *
     * The reference passed to `onAnimationReaped` points to a
     * locally-moved copy on the controller's stack, valid for the
     * duration of the hook only. See the subclass-hooks reference
     * lifetime contract.
     *
     * Safe to call with @p clock == nullptr (no-op, nothing matches
     * the fallback-sentinel shape). Returns the number of reaped
     * animations so callers can log or assert.
     */
    int reapAnimationsForClock(const IMotionClock* clock)
    {
        if (!clock) {
            return 0;
        }
        QVarLengthArray<SlotRef, kMaxInlineHandlesPerTick> snapshot;
        for (const std::uint32_t slotIdx : m_denseActive) {
            const Slot& slot = slotAt(slotIdx);
            if (slot.anim.spec().clock == clock) {
                snapshot.append({slotIdx, slot.generation});
            }
        }
        int reaped = 0;
        for (const SlotRef& ref : snapshot) {
            const Slot& slot = slotAt(ref.slotIdx);
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            if (slot.anim.spec().clock != clock) {
                continue;
            }
            reapSlot(ref.slotIdx);
            ++reaped;
        }
        return reaped;
    }

    /// Reap every active animation, firing onAnimationReaped and onRepaintNeeded.
    int reapAllAnimations()
    {
        QVarLengthArray<SlotRef, kMaxInlineHandlesPerTick> snapshot;
        snapshot.reserve(static_cast<qsizetype>(m_denseActive.size()));
        for (const std::uint32_t slotIdx : m_denseActive) {
            snapshot.append({slotIdx, slotAt(slotIdx).generation});
        }
        int reaped = 0;
        for (const SlotRef& ref : snapshot) {
            const Slot& slot = slotAt(ref.slotIdx);
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            reapSlot(ref.slotIdx);
            ++reaped;
        }
        return reaped;
    }

    // ─────── State queries ───────

    bool isAnimatingToTarget(Handle handle, const QRectF& target) const
    {
        const std::uint32_t slotIdx = findSlotIndex(handle);
        if (slotIdx == kInvalidIndex) {
            return false;
        }
        const QRectF to = slotAt(slotIdx).anim.to();
        return qAbs(to.x() - target.x()) < kRectSizeEpsilonPx && qAbs(to.y() - target.y()) < kRectSizeEpsilonPx
            && qAbs(to.width() - target.width()) < kRectSizeEpsilonPx
            && qAbs(to.height() - target.height()) < kRectSizeEpsilonPx;
    }

    /// Current interpolated rect for @p handle, or @p fallback when
    /// no animation exists. The fallback is required (no default) so
    /// callers make an explicit choice.
    QRectF currentValue(Handle handle, const QRectF& fallback) const
    {
        const std::uint32_t slotIdx = findSlotIndex(handle);
        if (slotIdx == kInvalidIndex) {
            return fallback;
        }
        return slotAt(slotIdx).anim.value();
    }

    /// Raw access to the AnimatedValue. Returns nullptr when no
    /// animation exists for @p handle.
    ///
    /// ## Pointer lifetime
    ///
    /// Paged slot storage guarantees that element addresses survive
    /// insertions, lookup growth, and mutations on other handles.
    /// Displacing the same handle reuses its slot in place.
    /// The pointer does not survive removeAnimation(handle), clear(),
    /// or completion/abandonment in advanceAnimations().
    const AnimatedValue<QRectF>* animationFor(Handle handle) const
    {
        const std::uint32_t slotIdx = findSlotIndex(handle);
        return (slotIdx == kInvalidIndex) ? nullptr : &slotAt(slotIdx).anim;
    }

    /// Bounding rect covering the full animation path including curve
    /// overshoot, with the adapter's @ref expandedPadding applied.
    /// Returns an empty rect if no animation exists for @p handle.
    QRectF animationBounds(Handle handle) const
    {
        const std::uint32_t slotIdx = findSlotIndex(handle);
        if (slotIdx == kInvalidIndex) {
            return QRectF();
        }
        const Slot& slot = slotAt(slotIdx);
        const QMarginsF padding = expandedPadding(handle, slot.anim);
        return slot.anim.bounds().marginsAdded(padding);
    }

    // ─────── Per-frame ───────

    /**
     * @brief Advance every in-flight animation by one paint tick.
     *
     * Pulls `dt` from the injected clock's `now()`. Completion hooks may
     * re-enter the controller; slots are validated by generation without
     * per-tick hash lookups.
     */
    void advanceAnimations()
    {
        if (m_denseActive.empty()) {
            return;
        }

        QVarLengthArray<SlotRef, kMaxInlineHandlesPerTick> snapshot;
        snapshot.reserve(static_cast<qsizetype>(m_denseActive.size()));
        for (const std::uint32_t slotIdx : m_denseActive) {
            snapshot.append({slotIdx, slotAt(slotIdx).generation});
        }

        for (const SlotRef& ref : snapshot) {
            Slot& slot = slotAt(ref.slotIdx);
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            const Handle handle = slot.handle;
            if (!isHandleValid(handle)) {
                AnimatedValue<QRectF> abandoned = std::move(slot.anim);
                releaseSlot(ref.slotIdx);
                onAnimationAbandoned(handle, abandoned);
                continue;
            }

            if (IMotionClock* resolved = clockForHandle(handle)) {
                IMotionClock* current = slot.anim.spec().clock;
                if (resolved != current && IMotionClock::epochCompatible(current, resolved)) {
                    slot.anim.rebindClock(resolved);
                }
            }

            slot.anim.advance();

            // Paged slots have stable addresses; generation check catches any
            // re-entrant removal or replacement during advance() in O(1).
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }

            if (slot.anim.isComplete()) {
                const QMarginsF padding = expandedPadding(handle, slot.anim);
                const QRectF bounds = slot.anim.bounds().marginsAdded(padding);
                AnimatedValue<QRectF> finished = std::move(slot.anim);
                releaseSlot(ref.slotIdx);
                onAnimationComplete(handle, finished);
                if (bounds.isValid()) {
                    onRepaintNeeded(handle, bounds);
                }
            }
        }
    }

    /**
     * @brief Schedule per-frame repaints covering every in-flight
     *        animation's bounds. Call from postPaintScreen().
     */
    void scheduleRepaints() const
    {
        for (const std::uint32_t slotIdx : m_denseActive) {
            const Slot& slot = slotAt(slotIdx);
            const QMarginsF padding = expandedPadding(slot.handle, slot.anim);
            const QRectF bounds = slot.anim.bounds().marginsAdded(padding);
            if (bounds.isValid()) {
                onRepaintNeeded(slot.handle, bounds);
            }
        }
    }

protected:
    // ─────── Subclass hooks ───────
    //
    // ## Reference lifetime contract for `const AnimatedValue<QRectF>&`
    //
    // The reference parameter is valid for the duration of the hook
    // call only. For `onAnimationStarted` / `onAnimationRetargeted` the
    // reference points into `m_animations` (survives until the next
    // mutation on the same handle). For `onAnimationReplaced` /
    // `onAnimationComplete` the reference points to a locally-moved
    // copy on the controller's stack, it goes out of scope as soon
    // as the hook returns. Hooks MUST NOT store the reference for
    // later use. If downstream code needs post-hook access, copy the
    // interesting fields out by value (`anim.to()`, `anim.value()`,
    // etc.) before returning from the hook.

    virtual void onAnimationStarted(Handle /*handle*/, const AnimatedValue<QRectF>& /*anim*/)
    {
    }

    /**
     * @brief Fired when @ref startAnimation displaces an in-flight
     *        animation on the same handle.
     *
     * Semantically distinct from @ref onAnimationComplete, the
     * displaced animation did not reach its target. Consumers that
     * count lifecycle events observe exactly one terminating event per
     * started animation: complete, replaced, or explicit
     * @ref removeAnimation. Default no-op.
     *
     * ## Map state during the hook
     *
     * By the time this hook fires, `m_animations[handle]` already holds
     * the NEW segment, the displaced entry has been moved out into
     * the @p displaced parameter. A hook that inspects the controller
     * (`hasAnimation(handle)`, `animationFor(handle)`) observes the
     * new segment, not the displaced one. The @p displaced reference
     * is the only inspection path for the segment that just ended.
     *
     * This ordering is load-bearing for re-entrancy: a spec-level
     * `onValueChanged` callback on the currently-advancing
     * AnimatedValue that triggers this displacement must not observe
     * its own entry erased from the map under its feet. Move-assignment
     * preserves object identity, the displaced entry's destruction
     * runs only when @p displaced goes out of scope at hook exit.
     *
     * The @p displaced reference is scoped to the call, see the
     * lifetime contract above.
     */
    virtual void onAnimationReplaced(Handle /*handle*/, const AnimatedValue<QRectF>& /*displaced*/)
    {
    }

    /**
     * @brief Fired when @ref retarget redirects an in-flight animation.
     *
     * Distinct from @ref onAnimationStarted so adapters can tell a
     * fresh-start boundary (no prior visual state) from a mid-flight
     * redirect (visual continuity preserved). Default no-op, override
     * to splice in per-segment bookkeeping without double-counting
     * starts.
     */
    virtual void onAnimationRetargeted(Handle /*handle*/, const AnimatedValue<QRectF>& /*anim*/)
    {
    }

    /**
     * @brief Fired exactly once when an animation completes naturally.
     *
     * The @p anim reference is scoped to the call (points to a locally
     * moved-from map entry), see the lifetime contract above.
     */
    virtual void onAnimationComplete(Handle /*handle*/, const AnimatedValue<QRectF>& /*anim*/)
    {
    }

    /**
     * @brief Fired when @ref reapAnimationsForClock or @ref reapAllAnimations
     *        drops an animation.
     *
     * Distinct from @ref onAnimationComplete (the animation did not
     * reach its target) and @ref onAnimationReplaced (no new segment
     * is about to start in its place). Consumers that count lifecycle
     * events override this to balance started-vs-terminated accounting
     * under multi-output hotplug. Adapters that only care about
     * user-visible completion can leave the default no-op.
     *
     * The controller follows every call with
     * `onRepaintNeeded(handle, bounds)` so adapters do not need to
     * issue their own invalidation from this hook. The damage
     * bookkeeping is symmetric with the natural-completion path. See
     * @ref reapAnimationsForClock for the full contract.
     *
     * The @p anim reference is scoped to the call, see the lifetime
     * contract above.
     */
    virtual void onAnimationReaped(Handle /*handle*/, const AnimatedValue<QRectF>& /*reaped*/)
    {
    }

    /**
     * @brief Fired when `advanceAnimations` drops an animation because
     *        `isHandleValid(handle)` returned false mid-flight.
     *
     * Distinct from @ref onAnimationComplete (the animation did not
     * reach its target), @ref onAnimationReplaced (no new segment is
     * taking its place), and @ref onAnimationReaped (batch reap via
     * reapAnimationsForClock or reapAllAnimations, not handle invalidation). Consumers that maintain started-vs-
     * terminated event-count invariants override this to balance the
     * books when a window / scene item is destroyed mid-animation.
     * Adapters that only care about user-visible completion can leave
     * the default no-op.
     *
     * The @p anim reference is scoped to the call, see the lifetime
     * contract above.
     */
    virtual void onAnimationAbandoned(Handle /*handle*/, const AnimatedValue<QRectF>& /*anim*/)
    {
    }

    virtual void onRepaintNeeded(Handle /*handle*/, const QRectF& /*bounds*/) const
    {
    }

    virtual bool isHandleValid(Handle /*handle*/) const
    {
        return true;
    }

    virtual QMarginsF expandedPadding(Handle /*handle*/, const AnimatedValue<QRectF>& /*anim*/) const
    {
        return QMarginsF();
    }

    /**
     * @brief Resolve the clock to drive animations for @p handle.
     *
     * Default implementation returns the controller-wide `m_clock`
     * (the one set via `setClock()`). Override when per-handle routing
     * is required, e.g., a compositor adapter that binds animations
     * to the clock matching each window's current output so mixed
     * refresh-rate displays phase-lock independently.
     *
     * ## Call sites
     *
     * - `startAnimation`: captures the resolved clock into the
     *   animation's `MotionSpec`.
     * - `advanceAnimations`: re-resolves once per tick and rebinds
     *   (via `AnimatedValue::rebindClock`) if the pointer changed,      *   so a handle that migrates between outputs
     * mid-animation automatically follows. Rebind relies on the epoch contract (both clocks must be
     * `std::chrono::steady_clock`-backed). the shipped clocks both meet this, so per-tick rebind is safe for all
     * in-tree consumers.
     *
     * Override implementations should be cheap (O(1) lookup) since
     * they are called on every `advanceAnimations` tick per handle.
     */
    virtual IMotionClock* clockForHandle(Handle /*handle*/) const
    {
        return m_clock;
    }

    /// Return a positive maximum lifetime in milliseconds for stateful curves.
    /// Return std::nullopt (or a non-positive value) to keep the curve's
    /// pure-physics settle time.
    virtual std::optional<int> resolveMaxLifetimeMs(const Profile& /*profile*/) const
    {
        return std::nullopt;
    }

private:
    static constexpr std::uint32_t kInvalidIndex = std::numeric_limits<std::uint32_t>::max();
    static constexpr std::uint32_t kSlotsPerPage = 32;
    static constexpr int kMaxInlineHandlesPerTick = 64;

    struct Slot
    {
        AnimatedValue<QRectF> anim;
        Handle handle{};
        std::uint64_t generation = 0;
        std::uint32_t densePos = kInvalidIndex;
        bool alive = false;
    };

    struct SlotPage
    {
        std::array<Slot, kSlotsPerPage> slots;
    };

    struct SlotRef
    {
        std::uint32_t slotIdx = kInvalidIndex;
        std::uint64_t generation = 0;
    };

    struct LookupBucket
    {
        Handle handle{};
        std::uint32_t slotIdx = kInvalidIndex;
        bool occupied = false;
    };

    static std::size_t mixHash(const Handle& handle) noexcept
    {
        std::uint64_t h = static_cast<std::uint64_t>(std::hash<Handle>{}(handle));
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        return static_cast<std::size_t>(h);
    }

    Slot& slotAt(std::uint32_t slotIdx)
    {
        return m_pages[slotIdx / kSlotsPerPage]->slots[slotIdx % kSlotsPerPage];
    }

    const Slot& slotAt(std::uint32_t slotIdx) const
    {
        return m_pages[slotIdx / kSlotsPerPage]->slots[slotIdx % kSlotsPerPage];
    }

    std::uint32_t findSlotIndex(const Handle& handle) const
    {
        if (m_lookup.empty()) {
            return kInvalidIndex;
        }
        const std::size_t mask = m_lookup.size() - 1;
        std::size_t idx = mixHash(handle) & mask;
        while (m_lookup[idx].occupied) {
            if (m_lookup[idx].handle == handle) {
                return m_lookup[idx].slotIdx;
            }
            idx = (idx + 1) & mask;
        }
        return kInvalidIndex;
    }

    void growLookup(std::size_t newCap)
    {
        std::vector<LookupBucket> next(newCap);
        const std::size_t mask = newCap - 1;
        for (const LookupBucket& old : m_lookup) {
            if (!old.occupied) {
                continue;
            }
            std::size_t idx = mixHash(old.handle) & mask;
            while (next[idx].occupied) {
                idx = (idx + 1) & mask;
            }
            next[idx] = old;
        }
        m_lookup = std::move(next);
    }

    void insertLookup(const Handle& handle, std::uint32_t slotIdx)
    {
        if (m_lookup.empty() || (m_denseActive.size() + 1) * 2 > m_lookup.size()) {
            growLookup(m_lookup.empty() ? 32 : m_lookup.size() * 2);
        }
        const std::size_t mask = m_lookup.size() - 1;
        std::size_t idx = mixHash(handle) & mask;
        while (m_lookup[idx].occupied) {
            if (m_lookup[idx].handle == handle) {
                m_lookup[idx].slotIdx = slotIdx;
                return;
            }
            idx = (idx + 1) & mask;
        }
        m_lookup[idx].handle = handle;
        m_lookup[idx].slotIdx = slotIdx;
        m_lookup[idx].occupied = true;
    }

    void eraseLookup(const Handle& handle)
    {
        if (m_lookup.empty()) {
            return;
        }
        const std::size_t mask = m_lookup.size() - 1;
        std::size_t idx = mixHash(handle) & mask;
        while (m_lookup[idx].occupied) {
            if (m_lookup[idx].handle == handle) {
                // Backward-shift deletion keeps probe chains compact with no tombstones.
                std::size_t emptyIdx = idx;
                std::size_t scan = (idx + 1) & mask;
                while (m_lookup[scan].occupied) {
                    const std::size_t ideal = mixHash(m_lookup[scan].handle) & mask;
                    const std::size_t distScan = (scan - ideal) & mask;
                    const std::size_t distEmpty = (emptyIdx - ideal) & mask;
                    if (distEmpty < distScan) {
                        m_lookup[emptyIdx] = std::move(m_lookup[scan]);
                        emptyIdx = scan;
                    }
                    scan = (scan + 1) & mask;
                }
                m_lookup[emptyIdx].occupied = false;
                m_lookup[emptyIdx].slotIdx = kInvalidIndex;
                m_lookup[emptyIdx].handle = Handle{};
                return;
            }
            idx = (idx + 1) & mask;
        }
    }

    std::uint32_t acquireSlot(const Handle& handle, AnimatedValue<QRectF> anim, std::uint64_t generation)
    {
        if (m_freeSlots.empty()) {
            const std::uint32_t base = static_cast<std::uint32_t>(m_pages.size() * kSlotsPerPage);
            m_pages.push_back(std::make_unique<SlotPage>());
            m_freeSlots.reserve(m_freeSlots.size() + kSlotsPerPage);
            for (std::uint32_t i = kSlotsPerPage; i > 0; --i) {
                m_freeSlots.push_back(base + i - 1);
            }
        }
        const std::uint32_t slotIdx = m_freeSlots.back();
        m_freeSlots.pop_back();
        Slot& slot = slotAt(slotIdx);
        slot.anim = std::move(anim);
        slot.handle = handle;
        slot.generation = generation;
        slot.densePos = static_cast<std::uint32_t>(m_denseActive.size());
        slot.alive = true;
        m_denseActive.push_back(slotIdx);
        insertLookup(handle, slotIdx);
        return slotIdx;
    }

    void releaseSlot(std::uint32_t slotIdx)
    {
        Slot& slot = slotAt(slotIdx);
        if (!slot.alive) {
            return;
        }
        eraseLookup(slot.handle);
        const std::uint32_t densePos = slot.densePos;
        const std::uint32_t lastSlotIdx = m_denseActive.back();
        m_denseActive[densePos] = lastSlotIdx;
        slotAt(lastSlotIdx).densePos = densePos;
        m_denseActive.pop_back();

        slot.alive = false;
        slot.densePos = kInvalidIndex;
        slot.anim = {};
        slot.handle = Handle{};
        m_freeSlots.push_back(slotIdx);
    }

    /// Erase @p slotIdx before notifying hooks so re-entrant calls observe clean
    /// state, then schedule padded damage over the vacated animation's bounds.
    void reapSlot(std::uint32_t slotIdx)
    {
        Slot& slot = slotAt(slotIdx);
        const Handle handle = slot.handle;
        const QMarginsF padding = expandedPadding(handle, slot.anim);
        const QRectF bounds = slot.anim.bounds().marginsAdded(padding);
        AnimatedValue<QRectF> reapedAnim = std::move(slot.anim);
        releaseSlot(slotIdx);
        onAnimationReaped(handle, reapedAnim);
        if (bounds.isValid()) {
            onRepaintNeeded(handle, bounds);
        }
    }

    /// Central clamp for every write path into @c m_profile.
    static void clampProfile(Profile& profile)
    {
        if (profile.duration) {
            if (!std::isfinite(*profile.duration)) {
                profile.duration.reset();
            } else {
                profile.duration = qBound(qreal(0.0), *profile.duration, kMaxDurationMs);
            }
        }
        if (profile.minDistance) {
            profile.minDistance = qBound(0, *profile.minDistance, kMaxMinDistancePx);
        }
    }

    std::vector<std::unique_ptr<SlotPage>> m_pages;
    std::vector<std::uint32_t> m_freeSlots;
    std::vector<std::uint32_t> m_denseActive;
    std::vector<LookupBucket> m_lookup;
    std::uint64_t m_nextGeneration = 1;
    IMotionClock* m_clock = nullptr;
    // minDistance lives on m_profile.minDistance, no separate field.
    // setMinDistance/setProfile both write through. MinDistance() reads
    // m_profile.effectiveMinDistance(). Single source of truth, round-
    // trips through Profile serialization, and settings UIs can use
    // either entry point interchangeably.
    Profile m_profile;
    // Controller-configured default stamped into every new animation's
    // MotionSpec at startAnimation time. The two-argument retarget()
    // overloads read the stamped per-animation value back out so a
    // policy change only affects subsequent starts, not in-flight
    // animations (config-reload immutability, same contract as
    // setProfile).
    RetargetPolicy m_retargetPolicy = RetargetPolicy::PreserveVelocity;
    bool m_enabled = true;
};

} // namespace PhosphorAnimation
