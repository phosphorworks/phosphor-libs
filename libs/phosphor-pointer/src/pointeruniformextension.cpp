// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPointer/PointerUniformExtension.h>

#include <PhosphorPointer/PointerShaderContract.h>
#include <PhosphorShaders/BaseUniforms.h>

#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace PhosphorPointerShaders {

PointerUniformExtension::PointerUniformExtension()
{
    std::memset(&m_data, 0, sizeof(m_data));
    // No press or release yet: the contract's "none this session" sentinel.
    constexpr float never = static_cast<float>(PointerShaderContract::kNeverSeconds);
    m_data.uPointerPress[2] = never;
    m_data.uPointerRelease[2] = never;
    // No motion yet, unit scale.
    m_data.uPointerState[1] = never;
    m_data.uPointerState[2] = 1.0f;
    // An SDR output with sRGB colors.
    m_data.uOutputInfo[1] = 1.0f;
    for (int i = 0; i < 3; ++i) {
        m_data.uOutputColorMatrix[i][i] = 1.0f;
    }
}

void PointerUniformExtension::setOutputColor(bool isLinear, float peak, const std::array<float, 12>& matrixColumns)
{
    static_assert(sizeof(m_data.uOutputColorMatrix) == sizeof(matrixColumns));
    const float safePeak = (std::isfinite(peak) && peak > 1.0f) ? peak : 1.0f;
    QMutexLocker lock(&m_mutex);
    bool changed = setVec4Locked(m_data.uOutputInfo, isLinear ? 1.0f : 0.0f, safePeak, 0.0f, 0.0f);
    if (std::memcmp(m_data.uOutputColorMatrix, matrixColumns.data(), sizeof(matrixColumns)) != 0) {
        std::memcpy(m_data.uOutputColorMatrix, matrixColumns.data(), sizeof(matrixColumns));
        changed = true;
    }
    if (changed) {
        m_dirty.store(true, std::memory_order_release);
    }
}

int PointerUniformExtension::extensionSize() const
{
    return static_cast<int>(sizeof(m_data));
}

void PointerUniformExtension::write(char* buffer, int offset) const
{
    QMutexLocker lock(&m_mutex);
    std::memcpy(buffer + offset, &m_data, sizeof(m_data));
}

bool PointerUniformExtension::isDirty() const
{
    return m_dirty.load(std::memory_order_acquire);
}

void PointerUniformExtension::clearDirty()
{
    m_dirty.store(false, std::memory_order_release);
}

bool PointerUniformExtension::setVec4Locked(float (&dst)[4], float x, float y, float z, float w)
{
    if (dst[0] == x && dst[1] == y && dst[2] == z && dst[3] == w) {
        return false;
    }
    dst[0] = x;
    dst[1] = y;
    dst[2] = z;
    dst[3] = w;
    return true;
}

bool PointerUniformExtension::setVelocityLocked(const QVector2D& velocity, double filteredSpeed)
{
    const float vx = velocity.x();
    const float vy = velocity.y();
    const float speed = std::sqrt(vx * vx + vy * vy);
    return setVec4Locked(m_data.uPointerVelocity, vx, vy, speed, static_cast<float>(filteredSpeed));
}

bool PointerUniformExtension::setPressLocked(const QPointF& pos, double secondsSince, int button)
{
    return setVec4Locked(m_data.uPointerPress, static_cast<float>(pos.x()), static_cast<float>(pos.y()),
                         static_cast<float>(secondsSince), static_cast<float>(button));
}

bool PointerUniformExtension::setReleaseLocked(const QPointF& pos, double secondsSince, int button)
{
    return setVec4Locked(m_data.uPointerRelease, static_cast<float>(pos.x()), static_cast<float>(pos.y()),
                         static_cast<float>(secondsSince), static_cast<float>(button));
}

bool PointerUniformExtension::setStateLocked(int buttonsMask, double idleSeconds, double scale)
{
    // .w is the trail count, owned by setTrail; keep it.
    return setVec4Locked(m_data.uPointerState, static_cast<float>(buttonsMask), static_cast<float>(idleSeconds),
                         static_cast<float>(scale), m_data.uPointerState[3]);
}

bool PointerUniformExtension::setCursorRectLocked(const QRectF& rect)
{
    return setVec4Locked(m_data.uCursorRect, static_cast<float>(rect.x()), static_cast<float>(rect.y()),
                         static_cast<float>(rect.width()), static_cast<float>(rect.height()));
}

bool PointerUniformExtension::setFlagsLocked(bool hasSprite, double scale, float pressSeed, float releaseSeed)
{
    // Every flag lane in one write: the sprite flag from the frame, the reach
    // from the pack, scaled by the frame's canvas scale, and the seeds of the
    // last press and release.
    const float s = scale > 0.0 ? static_cast<float>(scale) : 1.0f;
    return setVec4Locked(m_data.uPointerFlags, hasSprite ? 1.0f : 0.0f, static_cast<float>(m_reachLogicalPx) * s,
                         PhosphorShaders::clampLegSeed(pressSeed), PhosphorShaders::clampLegSeed(releaseSeed));
}

bool PointerUniformExtension::setTrailLocked(std::span<const QVector4D> trail)
{
    const int count = static_cast<int>(std::min<size_t>(trail.size(), PointerShaderContract::kMaxTrailPoints));
    bool changed = false;
    for (int i = 0; i < count; ++i) {
        const QVector4D& v = trail[static_cast<size_t>(i)];
        float* dst = m_data.uPointerTrail[i];
        if (dst[0] != v.x() || dst[1] != v.y() || dst[2] != v.z() || dst[3] != v.w()) {
            dst[0] = v.x();
            dst[1] = v.y();
            dst[2] = v.z();
            dst[3] = v.w();
            changed = true;
        }
    }
    if (count < m_activeTrailCount) {
        // Zero only previously populated tail slots rather than scanning all 32 entries.
        std::memset(m_data.uPointerTrail + count, 0,
                    static_cast<size_t>(m_activeTrailCount - count) * sizeof(m_data.uPointerTrail[0]));
        changed = true;
    }
    m_activeTrailCount = count;

    const float countF = static_cast<float>(count);
    if (m_data.uPointerState[3] != countF) {
        m_data.uPointerState[3] = countF;
        changed = true;
    }
    return changed;
}

void PointerUniformExtension::setVelocity(const QVector2D& velocity, double filteredSpeed)
{
    QMutexLocker lock(&m_mutex);
    if (setVelocityLocked(velocity, filteredSpeed)) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setPress(const QPointF& pos, double secondsSince, int button)
{
    QMutexLocker lock(&m_mutex);
    if (setPressLocked(pos, secondsSince, button)) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setRelease(const QPointF& pos, double secondsSince, int button)
{
    QMutexLocker lock(&m_mutex);
    if (setReleaseLocked(pos, secondsSince, button)) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setState(int buttonsMask, double idleSeconds, double scale)
{
    QMutexLocker lock(&m_mutex);
    if (setStateLocked(buttonsMask, idleSeconds, scale)) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setCursorRect(const QRectF& rect)
{
    QMutexLocker lock(&m_mutex);
    if (setCursorRectLocked(rect)) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setHasCursorSprite(bool has)
{
    QMutexLocker lock(&m_mutex);
    // .y is the reach, owned by setReachLogicalPx / apply, and .zw the seeds,
    // owned by apply. Keep them.
    if (setVec4Locked(m_data.uPointerFlags, has ? 1.0f : 0.0f, m_data.uPointerFlags[1], m_data.uPointerFlags[2],
                      m_data.uPointerFlags[3])) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setReachLogicalPx(double reach)
{
    QMutexLocker lock(&m_mutex);
    m_reachLogicalPx = std::max(reach, 0.0);
    // Re-derive the device value against the scale already in the state lane
    // so a reach change lands this frame rather than on the next apply.
    const float scale = m_data.uPointerState[2] > 0.0f ? m_data.uPointerState[2] : 1.0f;
    if (setVec4Locked(m_data.uPointerFlags, m_data.uPointerFlags[0], static_cast<float>(m_reachLogicalPx) * scale,
                      m_data.uPointerFlags[2], m_data.uPointerFlags[3])) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::setTrail(std::span<const QVector4D> trail)
{
    QMutexLocker lock(&m_mutex);
    if (setTrailLocked(trail)) {
        m_dirty.store(true, std::memory_order_release);
    }
}

void PointerUniformExtension::apply(const PointerFrameState& state)
{
    // One lock for the whole frame. write() takes the same mutex, so the
    // render thread can never copy a tail with this frame's velocity and the
    // previous frame's trail: the frame lands atomically or not at all.
    QMutexLocker lock(&m_mutex);
    bool changed = false;
    changed |= setVelocityLocked(state.velocity, state.filteredSpeed);
    changed |= setPressLocked(state.pressPos, state.pressSecondsSince, state.pressButton);
    changed |= setReleaseLocked(state.releasePos, state.releaseSecondsSince, state.releaseButton);
    changed |= setStateLocked(state.buttons, state.idleSeconds, state.scale);
    changed |= setCursorRectLocked(state.cursorRect);
    changed |= setFlagsLocked(state.hasSprite, state.scale, state.pressSeed, state.releaseSeed);
    const int count = std::clamp(state.trailCount, 0, PointerShaderContract::kMaxTrailPoints);
    changed |= setTrailLocked(std::span<const QVector4D>(state.trail.data(), static_cast<size_t>(count)));
    if (changed) {
        m_dirty.store(true, std::memory_order_release);
    }
}

} // namespace PhosphorPointerShaders
