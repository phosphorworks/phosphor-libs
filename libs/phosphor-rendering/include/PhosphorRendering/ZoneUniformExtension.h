// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorRendering/ZoneShaderCommon.h>
#include <PhosphorShaders/IUniformExtension.h>

#include <QMutex>
#include <QMutexLocker>
#include <QtNumeric>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <span>

namespace PhosphorRendering {

/**
 * @brief IUniformExtension implementation for zone data.
 *
 * Appends zone arrays (zoneRects, zoneFillColors, zoneBorderColors, zoneParams)
 * plus the trailing zoneScale scalar after BaseUniforms in the UBO. Total
 * extension size is `kZoneExtensionBytes` (ZoneShaderCommon.h): the four arrays,
 * plus the scalar and the 12 pad bytes std140 needs to close the block on a
 * 16-byte boundary.
 *
 * The zone data layout matches the GLSL UBO declaration in common.glsl exactly,
 * and is binary-compatible with the zone region of ZoneShaderUniforms.
 *
 * @par Threading
 * write() runs on the render thread during prepare(); updateFromZones() runs
 * during the sync phase (updatePaintNode), which is ALSO the render thread,
 * with the GUI thread blocked — not the GUI thread, despite the name. Sync is
 * meant to block, but some Qt render loops can advance through prepare()
 * before the next sync fires, so m_mutex serializes reads and writes of
 * m_data to prevent torn copies.
 */
class ZoneUniformExtension : public PhosphorShaders::IUniformExtension
{
public:
    ZoneUniformExtension()
    {
        // Value-initialize rather than memset: the default member initializers
        // on ZoneExtensionData make it non-trivially-default-constructible, so a
        // memset trips -Wclass-memaccess in every including TU. `= {}` zeroes
        // the arrays AND applies the zoneScale = 1.0f default, which is the
        // identity the shader needs until the item reports the real
        // device-pixel ratio. A zeroed scale would multiply every radius and
        // border width to 0, so a fresh overlay's first frames would render
        // square-cornered and border-less before the first setScale() lands.
        m_data = {};
    }

    int extensionSize() const override
    {
        return static_cast<int>(sizeof(m_data));
    }

    void write(char* buffer, int offset) const override
    {
        QMutexLocker lock(&m_mutex);
        std::memcpy(buffer + offset, &m_data, sizeof(m_data));
    }

    bool isDirty() const override
    {
        return m_dirty.load(std::memory_order_acquire);
    }

    void clearDirty() override
    {
        m_dirty.store(false, std::memory_order_release);
    }

    /// Update zone data from a vector of ZoneData. Called from the sync phase
    /// (updatePaintNode), which runs on the render thread with the GUI thread
    /// blocked. Mutex-guarded against a concurrent write() — see the class
    /// Threading note for why blocking is not sufficient on its own.
    void updateFromZones(const QVector<ZoneData>& zones)
    {
        updateFromZonesSpan(std::span<const ZoneData>(zones.constData(), static_cast<std::size_t>(zones.size())));
    }

    /// Update zone data from a contiguous span of ZoneData. Writes only active
    /// slots, zeroes newly vacated tail slots in contiguous blocks, and marks
    /// the extension dirty only when at least one UBO float changed.
    void updateFromZonesSpan(std::span<const ZoneData> zones)
    {
        QMutexLocker lock(&m_mutex);
        const int count = static_cast<int>(std::min<std::size_t>(zones.size(), static_cast<std::size_t>(MaxZones)));
        bool changed = false;

        auto writeVec4 = [&changed](float (&dst)[4], float x, float y, float z, float w) {
            if (dst[0] != x || dst[1] != y || dst[2] != z || dst[3] != w) {
                dst[0] = x;
                dst[1] = y;
                dst[2] = z;
                dst[3] = w;
                changed = true;
            }
        };

        for (int i = 0; i < count; ++i) {
            const ZoneData& zone = zones[static_cast<std::size_t>(i)];
            writeVec4(m_data.zoneRects[i], static_cast<float>(zone.rect.x()), static_cast<float>(zone.rect.y()),
                      static_cast<float>(zone.rect.width()), static_cast<float>(zone.rect.height()));
            writeVec4(m_data.zoneFillColors[i], static_cast<float>(zone.fillColor.redF()),
                      static_cast<float>(zone.fillColor.greenF()), static_cast<float>(zone.fillColor.blueF()),
                      static_cast<float>(zone.fillColor.alphaF()));
            writeVec4(m_data.zoneBorderColors[i], static_cast<float>(zone.borderColor.redF()),
                      static_cast<float>(zone.borderColor.greenF()), static_cast<float>(zone.borderColor.blueF()),
                      static_cast<float>(zone.borderColor.alphaF()));
            writeVec4(m_data.zoneParams[i], zone.borderRadius, zone.borderWidth, zone.isHighlighted ? 1.0f : 0.0f,
                      static_cast<float>(zone.zoneNumber));
        }

        if (count < m_populatedZones) {
            const std::size_t clearBytes = static_cast<std::size_t>(m_populatedZones - count) * sizeof(float[4]);
            std::memset(m_data.zoneRects + count, 0, clearBytes);
            std::memset(m_data.zoneFillColors + count, 0, clearBytes);
            std::memset(m_data.zoneBorderColors + count, 0, clearBytes);
            std::memset(m_data.zoneParams + count, 0, clearBytes);
            changed = true;
        }
        m_populatedZones = count;

        if (changed) {
            m_dirty.store(true, std::memory_order_release);
        }
    }

    /// Set the logical-to-device scale the shader applies to the lengths in
    /// zoneParams (corner radius, border width). Called from the item's
    /// updatePaintNode sync phase with the same device-pixel ratio the node's
    /// resolution is scaled by, so `radius * uZoneScale` lands in the same
    /// device-px space as iResolution and vFragCoord.
    ///
    /// Separate from updateFromZones() because the two change on different
    /// clocks: zone contents churn per drag frame, the scale only when the
    /// overlay moves to a differently-scaled screen. Guarded by the same mutex
    /// and only marks dirty on an actual change, so a per-frame call from the
    /// sync phase costs nothing.
    ///
    /// @return false if @p scale was rejected as out of contract, true
    ///         otherwise (including a no-op re-set of the current value).
    ///         Rejection keeps the last good scale, which renders correctly but
    ///         is indistinguishable from working code, so the caller is
    ///         expected to report it. The check cannot log here: this library's
    ///         logging category is private to its src/ tree, and the caller
    ///         owns a category that names the actual subsystem anyway.
    [[nodiscard]] bool setScale(float scale)
    {
        // Reject values that would make the shader silently disappear rather
        // than degrade. The GLSL multiplies every radius and border width by
        // this: a NaN propagates through clamp() and takes the whole zone with
        // it, and zero or a negative collapses the corner to square with a
        // hairline border. Neither reads as a fault, so a bad value would be
        // mistaken for a design choice. A device-pixel ratio is always
        // positive and finite, so anything else is a caller bug; keep the last
        // good scale instead of rendering a lie.
        if (!(scale > 0.0f) || std::isinf(scale)) {
            return false;
        }
        QMutexLocker lock(&m_mutex);
        // qFuzzyCompare is undefined with a zero operand. Safe here only
        // because the guard above rejects zero/negative/NaN and zoneScale is
        // seeded to 1.0f, so neither argument can be 0.
        if (qFuzzyCompare(m_data.zoneScale, scale)) {
            return true;
        }
        m_data.zoneScale = scale;
        m_dirty.store(true, std::memory_order_release);
        return true;
    }

private:
    /// Raw zone extension data — matches the zone region of ZoneShaderUniforms exactly.
    struct alignas(16) ZoneExtensionData
    {
        float zoneRects[MaxZones][4];
        float zoneFillColors[MaxZones][4];
        float zoneBorderColors[MaxZones][4];
        float zoneParams[MaxZones][4];
        // Defaulted to identity for the same reason ZoneShaderUniforms::zoneScale
        // is, and the constructor now relies on it: a zero scale multiplies
        // every corner radius and border width to nothing, so a zone renders
        // square-cornered and border-less rather than failing visibly. The two
        // structs are asserted binary-identical below, so both need it.
        float zoneScale = 1.0f;
        float _pad_after_zoneScale[3] = {};
    };

    static_assert(sizeof(ZoneExtensionData) == kZoneExtensionBytes,
                  "ZoneExtensionData must be MaxZones * 4 arrays * 4 floats, plus the "
                  "zoneScale scalar and its std140 tail pad");
    // Field offsets must match the GLSL UBO layout in common.glsl exactly.
    // Reordering or inserting fields here silently breaks shader rendering
    // (no compile error, just wrong colors/positions on every zone).
    static_assert(offsetof(ZoneExtensionData, zoneRects) == 0, "zoneRects must be first");
    static_assert(offsetof(ZoneExtensionData, zoneFillColors) == sizeof(float[MaxZones][4]),
                  "zoneFillColors must follow zoneRects with no gap");
    static_assert(offsetof(ZoneExtensionData, zoneBorderColors) == 2 * sizeof(float[MaxZones][4]),
                  "zoneBorderColors must follow zoneFillColors with no gap");
    static_assert(offsetof(ZoneExtensionData, zoneParams) == 3 * sizeof(float[MaxZones][4]),
                  "zoneParams must follow zoneBorderColors with no gap");
    static_assert(offsetof(ZoneExtensionData, zoneScale) == 4 * sizeof(float[MaxZones][4]),
                  "zoneScale must follow zoneParams with no gap");
    // Verify ZoneExtensionData is binary-identical to the zone region of
    // ZoneShaderUniforms (BaseUniforms + this == ZoneShaderUniforms layout).
    static_assert(sizeof(ZoneExtensionData) == sizeof(ZoneShaderUniforms) - sizeof(PhosphorShaders::BaseUniforms),
                  "ZoneExtensionData size must match ZoneShaderUniforms zone region size");

    ZoneExtensionData m_data;
    int m_populatedZones = 0;
    mutable QMutex m_mutex;
    std::atomic<bool> m_dirty{true};
};

} // namespace PhosphorRendering
