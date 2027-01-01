// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorPointer/PointerFrameState.h>
#include <PhosphorPointer/PointerShaderUniforms.h>
#include <PhosphorPointer/phosphorpointer_export.h>

#include <PhosphorShaders/IUniformExtension.h>

#include <QMutex>
#include <QPointF>
#include <QRectF>
#include <QVector2D>
#include <QVector4D>

#include <array>
#include <atomic>
#include <span>

namespace PhosphorPointerShaders {

/// IUniformExtension that appends `PointerUniformsTail` after
/// `PhosphorShaders::BaseUniforms` in the preview runtime's UBO. Modeled on
/// `PhosphorAnimation::AnimationUniformExtension`: a mutex serializes the
/// GUI-thread setters against the render thread's `write`, and an atomic
/// dirty flag tells the node when to re-upload the tail.
///
/// `requiresPhysicalResolution()` keeps the default (true): the pointer
/// canvas is the output in device px, so `iResolution` must be device px too.
class PHOSPHORPOINTER_EXPORT PointerUniformExtension : public PhosphorShaders::IUniformExtension
{
public:
    PointerUniformExtension();

    int extensionSize() const override;
    void write(char* buffer, int offset) const override;
    bool isDirty() const override;
    void clearDirty() override;

    /// `uPointerVelocity`: .xy = @p velocity in device px/s, .z its length,
    /// .w = @p filteredSpeed (`PointerFrameState::filteredSpeed`).
    ///
    /// filteredSpeed is required rather than defaulted. It is the lane
    /// `pointerFilteredSpeed()` reads, and every speed gate in the pack family
    /// is built on it, so a caller that omitted it would silently gate every
    /// pack shut instead of failing to compile.
    void setVelocity(const QVector2D& velocity, double filteredSpeed);

    /// `uPointerPress`: canvas px, seconds since the press, button code.
    void setPress(const QPointF& pos, double secondsSince, int button);

    /// `uPointerRelease`: same shape as `setPress`.
    void setRelease(const QPointF& pos, double secondsSince, int button);

    /// `uPointerState.xyz`: pressed-button bitmask, seconds since the last
    /// motion, logical-to-device scale. `.w` (trail count) is owned by
    /// `setTrail`.
    void setState(int buttonsMask, double idleSeconds, double scale);

    /// `uCursorRect` in canvas px.
    void setCursorRect(const QRectF& rect);

    /// `uPointerFlags.x`. Leaves `.y` (the reach) alone.
    void setHasCursorSprite(bool has);

    /// The pack's resolved reach in LOGICAL px, as `resolvedReach()` gives
    /// it. Held here rather than passed per frame because it changes with the
    /// pack or its parameters, not with the pointer; `apply` multiplies it by
    /// the frame's scale on the way to `uPointerFlags.y`.
    void setReachLogicalPx(double reach);

    /// `uPointerTrail` (truncated to `kMaxTrailPoints`, the rest zeroed) and
    /// `uPointerState.w` = the count actually filled. @p trail is newest
    /// first, as `PointerFrameState::trail` holds it.
    void setTrail(std::span<const QVector4D> trail);

    /// `uOutputInfo` and `uOutputColorMatrix`: if the target holds linear
    /// light, the brightest white of the output relative to SDR white (1.0 or
    /// more), and three columns of four floats that convert linear light with
    /// sRGB primaries to the primaries of the target.
    void setOutputColor(bool isLinear, float peak, const std::array<float, 12>& matrixColumns);

    /// Push a whole frame at once. Atomic with respect to `write`: the mutex
    /// is held for the whole frame, so the render thread copies either the
    /// previous frame's tail or this one, never a mix of the two.
    void apply(const PointerFrameState& state);

private:
    // The *Locked helpers update m_data with m_mutex held and return true when
    // any lane changes. Public setters lock around one helper. apply() locks
    // once and performs one atomic release store when any lane changes.
    bool setVec4Locked(float (&dst)[4], float x, float y, float z, float w);
    bool setVelocityLocked(const QVector2D& velocity, double filteredSpeed);
    bool setPressLocked(const QPointF& pos, double secondsSince, int button);
    bool setReleaseLocked(const QPointF& pos, double secondsSince, int button);
    bool setStateLocked(int buttonsMask, double idleSeconds, double scale);
    bool setCursorRectLocked(const QRectF& rect);
    bool setFlagsLocked(bool hasSprite, double scale, float pressSeed, float releaseSeed);
    bool setTrailLocked(std::span<const QVector4D> trail);

    PointerUniformsTail m_data;
    double m_reachLogicalPx = 0.0;
    int m_activeTrailCount = 0;
    mutable QMutex m_mutex;
    std::atomic<bool> m_dirty{true};
};

} // namespace PhosphorPointerShaders
