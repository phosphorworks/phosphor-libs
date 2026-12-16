// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "surfaceanimator_p.h"

#include <PhosphorAnimation/AnimationLimits.h>
#include <PhosphorRendering/ShaderEffect.h>

namespace PhosphorAnimationLayer {

/// Drive every active animation by one tick using a reused generational
/// snapshot buffer (zero steady-state heap allocations and zero key lookups).
void SurfaceAnimator::Private::tickAll()
{
    drainPendingRetireSlots();

    // Sweep stale reuse entries whose QPointers all auto-nulled independently.
    for (std::size_t i = 0; i < m_pendingReuse.size();) {
        const PendingReuseShader& p = m_pendingReuse[i].pending;
        if (!p.shaderItem && !p.shaderSource && !p.shaderAnchor) {
            m_pendingReuse[i] = std::move(m_pendingReuse.back());
            m_pendingReuse.pop_back();
        } else {
            ++i;
        }
    }

    m_tickScratch.clear();
    m_tickScratch.reserve(m_activeTrackSlots.size());
    for (const std::uint32_t slotIdx : m_activeTrackSlots) {
        m_tickScratch.push_back(TickRef{slotIdx, trackSlotAt(slotIdx).generation});
    }

    const qreal kMaxShaderDeltaSecs = static_cast<qreal>(PhosphorAnimation::Limits::MaxShaderTimeDeltaSeconds);
    const qint64 nowNs = m_clock.now().count();
    qreal shaderDeltaSecs = 0.0;
    if (m_lastShaderTickNs > 0) {
        shaderDeltaSecs = qBound(qreal(0.0), qreal(nowNs - m_lastShaderTickNs) / 1.0e9, kMaxShaderDeltaSecs);
    }
    m_lastShaderTickNs = nowNs;

    {
        struct AdvanceDepthGuard
        {
            Private& priv;
            explicit AdvanceDepthGuard(Private& p)
                : priv(p)
            {
                ++priv.m_inAdvanceDepth;
            }
            ~AdvanceDepthGuard()
            {
                --priv.m_inAdvanceDepth;
                if (priv.m_inAdvanceDepth == 0) {
                    priv.drainPendingRetireSlots();
                }
            }
        };
        AdvanceDepthGuard guard(*this);
        for (const TickRef& ref : m_tickScratch) {
            TrackSlot& slot = trackSlotAt(ref.slotIdx);
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            if (slot.opacity) {
                slot.opacity->advance();
            }
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            if (slot.scale) {
                slot.scale->advance();
            }
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            if (slot.shaderTime) {
                slot.shaderTime->advance();
            }
            if (!slot.alive || slot.generation != ref.generation) {
                continue;
            }
            if (slot.shaderItem) {
                pushDynamicShaderUniforms(slot, shaderDeltaSecs);
            }
        }
    }

    if (m_activeTrackSlots.empty() && m_driverTimer.isActive()) {
        m_driverTimer.stop();
        m_lastShaderTickNs = 0;
    }
}

void SurfaceAnimator::Private::pushDynamicShaderUniforms(TrackSlot& track, qreal deltaSecs)
{
    if (!track.shaderItem) {
        return;
    }
    track.shaderItem->setITimeDelta(deltaSecs);
    track.shaderItem->setIFrame(track.shaderFrameCount++);
    if (!m_audioSpectrum.isEmpty()) {
        track.shaderItem->setAudioSpectrum(m_audioSpectrum);
    }
}

void SurfaceAnimator::Private::seedShaderUniformsAtAttach(TrackSlot& track)
{
    track.shaderFrameCount = 0;
    if (!track.shaderItem) {
        return;
    }
    if (!m_audioSpectrum.isEmpty()) {
        track.shaderItem->setAudioSpectrum(m_audioSpectrum);
    }
    track.shaderItem->setIMouse(detail::hoverTrackerPosition(track.shaderItem.data()));
}

void SurfaceAnimator::Private::ensureDriving()
{
    if (!m_driverTimer.isActive()) {
        m_driverTimer.start();
    }
}

} // namespace PhosphorAnimationLayer
