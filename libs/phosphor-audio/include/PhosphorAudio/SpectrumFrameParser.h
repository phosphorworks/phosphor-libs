// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorAudio/AudioDefaults.h>
#include <PhosphorAudio/phosphoraudio_export.h>

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace PhosphorAudio {

/**
 * @brief QObject-free streaming ASCII spectrum parser and EMA smoother.
 *
 * Parses newline-delimited frames of semicolon-separated integers from CAVA
 * raw ASCII output into normalized [0.0, 1.0] float bars. Applies exponential
 * moving average smoothing in fixed-capacity contiguous storage.
 *
 * Steady-state framing and parsing perform zero heap allocations once the
 * internal staging buffer reaches working size (capped at kMaxBufferBytes).
 */
class PHOSPHORAUDIO_EXPORT SpectrumFrameParser
{
public:
    static constexpr int kDefaultAsciiMaxRange = 1000;
    static constexpr std::size_t kMaxBufferBytes = 65536;
    static constexpr std::size_t kMaxBars = static_cast<std::size_t>(Defaults::MaxBars);

    SpectrumFrameParser() = default;
    ~SpectrumFrameParser() = default;
    SpectrumFrameParser(const SpectrumFrameParser&) = default;
    SpectrumFrameParser& operator=(const SpectrumFrameParser&) = default;
    SpectrumFrameParser(SpectrumFrameParser&& other) noexcept;
    SpectrumFrameParser& operator=(SpectrumFrameParser&& other) noexcept;

    /// Parse one semicolon-delimited ASCII bar line into @p outBars.
    /// Returns the number of valid bars written, clamped to outBars.size().
    /// Returns 0 when @p asciiMaxRange <= 0 or no valid integer tokens exist.
    [[nodiscard]] static std::size_t parseAsciiLine(std::string_view line, std::span<float> outBars,
                                                    int asciiMaxRange = kDefaultAsciiMaxRange) noexcept;

    /// Append raw stdout bytes to the internal framing buffer.
    /// When buffered bytes exceed kMaxBufferBytes (65536 bytes), discards the
    /// oldest bytes, retains the newest kMaxBufferBytes / 2 bytes, and returns
    /// true. Returns false when it drops no bytes.
    bool appendChunk(std::string_view chunk);

    /// Advance through buffered lines until one valid frame is parsed and
    /// smoothed into smoothedSpectrum(). Returns false when @p asciiMaxRange <= 0
    /// or no complete valid frame remains. Any partial trailing line stays buffered.
    [[nodiscard]] bool nextFrame(float retainFactor, int asciiMaxRange = kDefaultAsciiMaxRange) noexcept;

    /// Apply exponential moving average smoothing to @p rawBars (at most
    /// kMaxBars bars) and return a view over the updated smoothed spectrum.
    /// Clamps each finite bar to [0.0, 1.0] and replaces non-finite bars with
    /// 0.0. Empty input leaves state unchanged.
    [[nodiscard]] std::span<const float> applyFrame(std::span<const float> rawBars, float retainFactor) noexcept;

    /// Latest smoothed spectrum frame, or empty before the first frame.
    [[nodiscard]] std::span<const float> smoothedSpectrum() const noexcept
    {
        return std::span<const float>(m_smoothedBars.data(), m_barCount);
    }

    /// Number of unread bytes currently buffered.
    [[nodiscard]] std::size_t pendingBytes() const noexcept
    {
        return m_pending.size() - m_readPos;
    }

    /// Clear buffered bytes and smoothed state while retaining buffer capacity.
    void reset() noexcept;

    /// Pre-allocate internal framing buffer capacity, clamped to kMaxBufferBytes.
    void reserveBuffer(std::size_t bytes);

private:
    void compactPending() noexcept;

    std::vector<char> m_pending;
    std::size_t m_readPos = 0;
    std::array<float, kMaxBars> m_rawBars{};
    std::array<float, kMaxBars> m_smoothedBars{};
    std::size_t m_barCount = 0;
};

} // namespace PhosphorAudio
