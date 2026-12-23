// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorAudio/IAudioSpectrumProvider.h>
#include <PhosphorAudio/phosphoraudio_export.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace PhosphorAudio {

/**
 * @brief QObject-free, data-oriented audio spectrum analyzer.
 *
 * Preallocates Structure-of-Arrays (SoA) FFT buffers, Hann window,
 * bit-reversal table, twiddle tables, PCM history, band tables, and smoothing
 * state during configure(). Steady-state pushInterleavedStereo() and
 * computeFrame() calls perform zero heap allocations and zero locks.
 */
class PHOSPHORAUDIO_EXPORT SpectrumAnalyzer
{
public:
    static constexpr std::uint32_t kDefaultSampleRate = 48000;
    static constexpr std::uint32_t kMinSampleRate = 8000;
    static constexpr std::uint32_t kMaxSampleRate = 384000;
    static constexpr std::size_t kLowRateFftSize = 2048;
    static constexpr std::size_t kHighRateFftSize = 4096;

    SpectrumAnalyzer();
    explicit SpectrumAnalyzer(const SpectrumOptions& options, std::uint32_t sampleRate = kDefaultSampleRate);
    ~SpectrumAnalyzer() = default;

    SpectrumAnalyzer(const SpectrumAnalyzer&) = default;
    SpectrumAnalyzer& operator=(const SpectrumAnalyzer&) = default;
    SpectrumAnalyzer(SpectrumAnalyzer&&) noexcept = default;
    SpectrumAnalyzer& operator=(SpectrumAnalyzer&&) noexcept = default;

    /// Clamp and sanitize an option set to canonical AudioDefaults bounds.
    /// Clamps numeric ranges and rounds odd bar counts up to even. Strips
    /// non-printable characters from inputSource and coerces empty or
    /// whitespace-only values to "auto".
    [[nodiscard]] static SpectrumOptions normalizedOptions(SpectrumOptions options);

    /// Normalize options, rebuild precomputed FFT and logarithmic band tables,
    /// resize flat SoA buffers, and reset analysis state.
    void configure(const SpectrumOptions& options, std::uint32_t sampleRate = kDefaultSampleRate);

    /// Append interleaved stereo float PCM frames (L, R, L, R, ...) into the
    /// sliding history buffers. Sanitizes non-finite samples to 0.0f. Performs
    /// zero heap allocations.
    void pushInterleavedStereo(std::span<const float> interleaved) noexcept;

    /// Compute one spectrum frame from the current PCM history and return a
    /// zero-copy span of length options().barCount with values in [0.0f, 1.0f].
    /// Performs zero heap allocations.
    [[nodiscard]] std::span<const float> computeFrame() noexcept;

    /// Zero-copy view over the latest computed spectrum frame.
    [[nodiscard]] std::span<const float> spectrumSpan() const noexcept
    {
        return m_outputBars;
    }

    [[nodiscard]] const SpectrumOptions& options() const noexcept
    {
        return m_options;
    }

    [[nodiscard]] std::uint32_t sampleRate() const noexcept
    {
        return m_sampleRate;
    }

    [[nodiscard]] std::size_t fftSize() const noexcept
    {
        return m_fftSize;
    }

    /// Zero PCM history and smoothing buffers and reset auto-gain without
    /// releasing preallocated storage.
    void reset() noexcept;

private:
    enum class MonoSelect {
        Left,
        Right,
        Average,
    };

    void rebuildFftTables();
    void rebuildBandTables();
    void analyzeChannel(MonoSelect source, std::size_t outputOffset) noexcept;
    void runFftInPlace() noexcept;
    void applyMonstercat(std::span<float> bars) noexcept;
    void applyWaves(std::span<float> bars) noexcept;

    SpectrumOptions m_options;
    std::uint32_t m_sampleRate = kDefaultSampleRate;
    std::size_t m_fftSize = kLowRateFftSize;
    std::size_t m_fftMask = kLowRateFftSize - 1;
    std::size_t m_channelBars = static_cast<std::size_t>(Defaults::DefaultBarCount) / 2;

    // Sliding stereo PCM circular history (SoA).
    std::vector<float> m_pcmLeft;
    std::vector<float> m_pcmRight;
    std::size_t m_pcmWritePos = 0;

    // Precomputed FFT lookup tables.
    std::vector<float> m_hannWindow;
    std::vector<std::uint32_t> m_bitRev;
    std::vector<float> m_twiddleCos;
    std::vector<float> m_twiddleSin;

    // Preallocated SoA FFT scratch and one-sided magnitude buffers.
    std::vector<float> m_fftReal;
    std::vector<float> m_fftImag;
    std::vector<float> m_magnitudes;

    // Precomputed logarithmic frequency band tables (SoA, length = m_channelBars).
    std::vector<std::uint32_t> m_bandStartBin;
    std::vector<std::uint32_t> m_bandEndBin;
    // Negative selects bin-range RMS integration. Values in [0.0f, 1.0f]
    // select sub-bin linear interpolation.
    std::vector<float> m_bandInterpWeight;
    std::vector<float> m_bandWeight;

    // Preallocated per-bar analysis and smoothing state (length = m_options.barCount).
    std::vector<float> m_rawBars;
    std::vector<float> m_workBars;
    std::vector<float> m_peakBars;
    std::vector<float> m_fallTime;
    std::vector<float> m_integralBars;
    std::vector<float> m_outputBars;

    // Precomputed per-frame DSP constants.
    float m_gain = 1.0f;
    float m_frameDt = 1.0f / static_cast<float>(Defaults::DefaultFramerate);
    float m_autoDuckAlpha = 0.1f;
    float m_autoBoostAlpha = 0.02f;
    float m_gravity = 4.0f;
    float m_integralAlpha = 0.65f;
    float m_extraAlpha = 0.5f;
};

} // namespace PhosphorAudio
