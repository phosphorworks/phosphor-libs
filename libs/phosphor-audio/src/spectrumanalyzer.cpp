// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/AudioDefaults.h>
#include <PhosphorAudio/SpectrumAnalyzer.h>

#include <QLatin1String>
#include <QString>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace PhosphorAudio {

namespace {

static_assert(Defaults::MinBars % 2 == 0, "MinBars must be even for stereo layout");
static_assert(Defaults::MaxBars % 2 == 0, "MaxBars must be even for stereo layout");
static_assert(Defaults::MaxLowerCutoffHz < Defaults::MinHigherCutoffHz,
              "Cutoff ranges must stay disjoint so lowerCutoffHz < higherCutoffHz");

constexpr float kSilenceEpsilon = 1e-5f;
constexpr float kAutoSensSignalFloor = 1e-5f;
constexpr float kMinAutoGain = 0.05f;
constexpr float kMaxAutoGain = 50.0f;
constexpr float kMonstercatDecay = 1.0f / 1.5f;
constexpr float kWavesDecay = 0.80f;

QString sanitizedInputSource(const QString& raw)
{
    QString out;
    out.reserve(raw.size());
    for (const QChar c : raw) {
        if (!c.isPrint()) {
            continue;
        }
        out.append(c);
    }
    return out.trimmed();
}

} // namespace

QString channelModeToString(ChannelMode mode)
{
    switch (mode) {
    case ChannelMode::MonoAverage:
        return QStringLiteral("mono-average");
    case ChannelMode::MonoLeft:
        return QStringLiteral("mono-left");
    case ChannelMode::MonoRight:
        return QStringLiteral("mono-right");
    case ChannelMode::Stereo:
        break;
    }
    return QStringLiteral("stereo");
}

ChannelMode channelModeFromString(const QString& mode)
{
    if (mode == QLatin1String("mono-average")) {
        return ChannelMode::MonoAverage;
    }
    if (mode == QLatin1String("mono-left")) {
        return ChannelMode::MonoLeft;
    }
    if (mode == QLatin1String("mono-right")) {
        return ChannelMode::MonoRight;
    }
    return ChannelMode::Stereo;
}

SpectrumOptions SpectrumAnalyzer::normalizedOptions(SpectrumOptions options)
{
    // Clamp before rounding odd bar counts up to even: MaxBars is even, so an
    // odd in-range value is strictly below MaxBars and +1 cannot overflow.
    options.barCount = std::clamp(options.barCount, Defaults::MinBars, Defaults::MaxBars);
    if ((options.barCount % 2) != 0) {
        ++options.barCount;
    }
    options.framerate = std::clamp(options.framerate, Defaults::MinFramerate, Defaults::MaxFramerate);
    options.sensitivity = std::clamp(options.sensitivity, Defaults::MinSensitivity, Defaults::MaxSensitivity);
    options.noiseReduction =
        std::clamp(options.noiseReduction, Defaults::MinNoiseReduction, Defaults::MaxNoiseReduction);
    options.lowerCutoffHz = std::clamp(options.lowerCutoffHz, Defaults::MinLowerCutoffHz, Defaults::MaxLowerCutoffHz);
    options.higherCutoffHz =
        std::clamp(options.higherCutoffHz, Defaults::MinHigherCutoffHz, Defaults::MaxHigherCutoffHz);
    if (!std::isfinite(options.extraSmoothing)) {
        options.extraSmoothing = Defaults::DefaultExtraSmoothing;
    }
    options.extraSmoothing =
        std::clamp(options.extraSmoothing, Defaults::MinExtraSmoothing, Defaults::MaxExtraSmoothing);

    options.inputSource = sanitizedInputSource(options.inputSource);
    if (options.inputSource.isEmpty()) {
        options.inputSource = QStringLiteral("auto");
    }
    return options;
}

SpectrumAnalyzer::SpectrumAnalyzer()
{
    configure(SpectrumOptions{}, kDefaultSampleRate);
}

SpectrumAnalyzer::SpectrumAnalyzer(const SpectrumOptions& options, std::uint32_t sampleRate)
{
    configure(options, sampleRate);
}

void SpectrumAnalyzer::configure(const SpectrumOptions& options, std::uint32_t sampleRate)
{
    m_options = normalizedOptions(options);
    const std::uint32_t effectiveRate = (sampleRate == 0) ? kDefaultSampleRate : sampleRate;
    m_sampleRate = std::clamp(effectiveRate, kMinSampleRate, kMaxSampleRate);
    m_fftSize = (m_sampleRate <= 48000U) ? kLowRateFftSize : kHighRateFftSize;
    m_fftMask = m_fftSize - 1;

    const auto totalBars = static_cast<std::size_t>(m_options.barCount);
    m_channelBars = (m_options.channelMode == ChannelMode::Stereo) ? (totalBars / 2) : totalBars;

    m_pcmLeft.assign(m_fftSize, 0.0f);
    m_pcmRight.assign(m_fftSize, 0.0f);
    m_pcmWritePos = 0;

    m_fftReal.assign(m_fftSize, 0.0f);
    m_fftImag.assign(m_fftSize, 0.0f);
    m_magnitudes.assign((m_fftSize / 2) + 1, 0.0f);

    m_rawBars.assign(totalBars, 0.0f);
    m_workBars.assign(totalBars, 0.0f);
    m_peakBars.assign(totalBars, 0.0f);
    m_fallTime.assign(totalBars, 0.0f);
    m_integralBars.assign(totalBars, 0.0f);
    m_outputBars.assign(totalBars, 0.0f);

    m_frameDt = 1.0f / static_cast<float>(m_options.framerate);
    m_autoDuckAlpha = 1.0f - std::exp(-m_frameDt / 0.12f);
    m_autoBoostAlpha = 1.0f - std::exp(-m_frameDt / 0.80f);

    const float nr = static_cast<float>(m_options.noiseReduction) / 100.0f;
    m_gravity = std::max(0.5f, (1.15f - nr) * 18.0f);
    m_integralAlpha = nr * 0.85f;
    m_extraAlpha = static_cast<float>(m_options.extraSmoothing);
    m_gain = static_cast<float>(m_options.sensitivity) / 100.0f;

    rebuildFftTables();
    rebuildBandTables();
}

void SpectrumAnalyzer::reset() noexcept
{
    std::fill(m_pcmLeft.begin(), m_pcmLeft.end(), 0.0f);
    std::fill(m_pcmRight.begin(), m_pcmRight.end(), 0.0f);
    m_pcmWritePos = 0;

    std::fill(m_rawBars.begin(), m_rawBars.end(), 0.0f);
    std::fill(m_workBars.begin(), m_workBars.end(), 0.0f);
    std::fill(m_peakBars.begin(), m_peakBars.end(), 0.0f);
    std::fill(m_fallTime.begin(), m_fallTime.end(), 0.0f);
    std::fill(m_integralBars.begin(), m_integralBars.end(), 0.0f);
    std::fill(m_outputBars.begin(), m_outputBars.end(), 0.0f);

    m_gain = static_cast<float>(m_options.sensitivity) / 100.0f;
}

void SpectrumAnalyzer::rebuildFftTables()
{
    m_hannWindow.resize(m_fftSize);
    m_bitRev.resize(m_fftSize);
    m_twiddleCos.resize(m_fftSize / 2);
    m_twiddleSin.resize(m_fftSize / 2);

    const double twoPiOverN = (2.0 * std::numbers::pi_v<double>) / static_cast<double>(m_fftSize);
    const unsigned int log2N = static_cast<unsigned int>(std::countr_zero(m_fftSize));

    for (std::size_t i = 0; i < m_fftSize; ++i) {
        m_hannWindow[i] = static_cast<float>(0.5 * (1.0 - std::cos(twoPiOverN * static_cast<double>(i))));

        std::uint32_t rev = 0;
        std::uint32_t x = static_cast<std::uint32_t>(i);
        for (unsigned int bit = 0; bit < log2N; ++bit) {
            rev = (rev << 1U) | (x & 1U);
            x >>= 1U;
        }
        m_bitRev[i] = rev;
    }

    const std::size_t halfN = m_fftSize / 2;
    for (std::size_t k = 0; k < halfN; ++k) {
        const double angle = -twoPiOverN * static_cast<double>(k);
        m_twiddleCos[k] = static_cast<float>(std::cos(angle));
        m_twiddleSin[k] = static_cast<float>(std::sin(angle));
    }
}

void SpectrumAnalyzer::rebuildBandTables()
{
    m_bandStartBin.resize(m_channelBars);
    m_bandEndBin.resize(m_channelBars);
    m_bandInterpWeight.resize(m_channelBars);
    m_bandWeight.resize(m_channelBars);

    const double nyquist = static_cast<double>(m_sampleRate) * 0.5;
    const double highHz = std::min(static_cast<double>(m_options.higherCutoffHz), nyquist);
    const double lowHz = std::min(static_cast<double>(m_options.lowerCutoffHz), highHz * 0.5);
    const double ratio = highHz / lowHz;
    const double binWidthHz = static_cast<double>(m_sampleRate) / static_cast<double>(m_fftSize);
    const std::uint32_t maxBin = static_cast<std::uint32_t>(m_fftSize / 2);
    const double invBars = 1.0 / static_cast<double>(m_channelBars);

    for (std::size_t b = 0; b < m_channelBars; ++b) {
        const double fLow = lowHz * std::pow(ratio, static_cast<double>(b) * invBars);
        const double fHigh = lowHz * std::pow(ratio, static_cast<double>(b + 1) * invBars);
        const double fCenter = std::sqrt(fLow * fHigh);

        const double fracLow = std::clamp(fLow / binWidthHz, 1.0, static_cast<double>(maxBin));
        const double fracHigh = std::clamp(fHigh / binWidthHz, fracLow, static_cast<double>(maxBin));
        const double fracCenter = std::clamp(fCenter / binWidthHz, 1.0, static_cast<double>(maxBin));

        const double firstCenter = std::ceil(fracLow);
        const double lastCenter = std::floor(fracHigh);

        if (firstCenter <= lastCenter) {
            const auto startBin = static_cast<std::uint32_t>(std::clamp(firstCenter, 1.0, static_cast<double>(maxBin)));
            const auto endBin = static_cast<std::uint32_t>(
                std::clamp(lastCenter, static_cast<double>(startBin), static_cast<double>(maxBin)));
            m_bandStartBin[b] = startBin;
            m_bandEndBin[b] = endBin;
            m_bandInterpWeight[b] = -1.0f;
        } else {
            const double floorCenter = std::floor(fracCenter);
            const auto bin0 = static_cast<std::uint32_t>(std::clamp(floorCenter, 1.0, static_cast<double>(maxBin)));
            const std::uint32_t bin1 = std::min(bin0 + 1U, maxBin);
            const float t = static_cast<float>(std::clamp(fracCenter - static_cast<double>(bin0), 0.0, 1.0));
            m_bandStartBin[b] = bin0;
            m_bandEndBin[b] = bin1;
            m_bandInterpWeight[b] = t;
        }

        // Mild perceptual tilt around 1 kHz so treble remains legible without
        // distorting single-tone peak placement.
        m_bandWeight[b] = static_cast<float>(std::pow(fCenter / 1000.0, 0.12));
    }
}

void SpectrumAnalyzer::pushInterleavedStereo(std::span<const float> interleaved) noexcept
{
    const std::size_t totalFrames = interleaved.size() / 2;
    if (totalFrames == 0) {
        return;
    }

    // If more than a full FFT window arrives at once, only the newest window
    // contributes to the next frame.
    const std::size_t startFrame = (totalFrames > m_fftSize) ? (totalFrames - m_fftSize) : 0;
    const float* src = interleaved.data();
    float* dstL = m_pcmLeft.data();
    float* dstR = m_pcmRight.data();
    std::size_t writePos = m_pcmWritePos;
    const std::size_t mask = m_fftMask;

    for (std::size_t f = startFrame; f < totalFrames; ++f) {
        const float rawL = src[f * 2];
        const float rawR = src[f * 2 + 1];
        dstL[writePos] = std::isfinite(rawL) ? rawL : 0.0f;
        dstR[writePos] = std::isfinite(rawR) ? rawR : 0.0f;
        writePos = (writePos + 1) & mask;
    }

    m_pcmWritePos = writePos;
}

void SpectrumAnalyzer::runFftInPlace() noexcept
{
    const std::size_t n = m_fftSize;
    float* real = m_fftReal.data();
    float* imag = m_fftImag.data();
    const float* twCos = m_twiddleCos.data();
    const float* twSin = m_twiddleSin.data();

    for (std::size_t len = 2; len <= n; len <<= 1U) {
        const std::size_t half = len >> 1U;
        const std::size_t step = n / len;
        for (std::size_t start = 0; start < n; start += len) {
            for (std::size_t j = 0; j < half; ++j) {
                const std::size_t twIdx = j * step;
                const float wr = twCos[twIdx];
                const float wi = twSin[twIdx];

                const std::size_t u = start + j;
                const std::size_t v = u + half;

                const float tr = wr * real[v] - wi * imag[v];
                const float ti = wr * imag[v] + wi * real[v];

                const float ur = real[u];
                const float ui = imag[u];

                real[u] = ur + tr;
                imag[u] = ui + ti;
                real[v] = ur - tr;
                imag[v] = ui - ti;
            }
        }
    }

    // Coherent Hann gain is 0.5, so one-sided sine amplitude scale is 4 / N.
    const std::size_t halfN = n / 2;
    const float interiorScale = 4.0f / static_cast<float>(n);
    const float endpointScale = 2.0f / static_cast<float>(n);
    float* mag = m_magnitudes.data();

    const float dcMag = std::abs(real[0]) * endpointScale;
    mag[0] = std::isfinite(dcMag) ? dcMag : 0.0f;
    for (std::size_t k = 1; k < halfN; ++k) {
        const float re = real[k];
        const float im = imag[k];
        const float m = std::sqrt(re * re + im * im) * interiorScale;
        mag[k] = std::isfinite(m) ? m : 0.0f;
    }
    const float nyquistMag = std::abs(real[halfN]) * endpointScale;
    mag[halfN] = std::isfinite(nyquistMag) ? nyquistMag : 0.0f;
}

void SpectrumAnalyzer::analyzeChannel(MonoSelect source, std::size_t outputOffset) noexcept
{
    const std::size_t n = m_fftSize;
    const std::size_t mask = m_fftMask;
    const std::size_t basePos = m_pcmWritePos;
    const float* pcmL = m_pcmLeft.data();
    const float* pcmR = m_pcmRight.data();
    const float* win = m_hannWindow.data();
    const std::uint32_t* bitRev = m_bitRev.data();
    float* real = m_fftReal.data();
    float* imag = m_fftImag.data();

    switch (source) {
    case MonoSelect::Left:
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t srcIdx = (basePos + i) & mask;
            const std::size_t dstIdx = bitRev[i];
            real[dstIdx] = pcmL[srcIdx] * win[i];
            imag[dstIdx] = 0.0f;
        }
        break;
    case MonoSelect::Right:
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t srcIdx = (basePos + i) & mask;
            const std::size_t dstIdx = bitRev[i];
            real[dstIdx] = pcmR[srcIdx] * win[i];
            imag[dstIdx] = 0.0f;
        }
        break;
    case MonoSelect::Average:
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t srcIdx = (basePos + i) & mask;
            const std::size_t dstIdx = bitRev[i];
            real[dstIdx] = 0.5f * (pcmL[srcIdx] + pcmR[srcIdx]) * win[i];
            imag[dstIdx] = 0.0f;
        }
        break;
    }

    runFftInPlace();

    const float* mag = m_magnitudes.data();
    const std::uint32_t* startBins = m_bandStartBin.data();
    const std::uint32_t* endBins = m_bandEndBin.data();
    const float* interpWeights = m_bandInterpWeight.data();
    const float* weights = m_bandWeight.data();
    float* out = m_rawBars.data() + outputOffset;

    for (std::size_t b = 0; b < m_channelBars; ++b) {
        const std::uint32_t lo = startBins[b];
        const std::uint32_t hi = endBins[b];
        const float interp = interpWeights[b];

        float bandValue = 0.0f;
        if (interp >= 0.0f) {
            bandValue = (1.0f - interp) * mag[lo] + interp * mag[hi];
        } else if (lo == hi) {
            bandValue = mag[lo];
        } else {
            float powerSum = 0.0f;
            for (std::uint32_t k = lo; k <= hi; ++k) {
                const float v = mag[k];
                powerSum += v * v;
            }
            bandValue = std::sqrt(powerSum);
        }

        out[b] = bandValue * weights[b];
    }
}

void SpectrumAnalyzer::applyMonstercat(std::span<float> bars) noexcept
{
    if (bars.size() < 2) {
        return;
    }
    for (std::size_t i = 1; i < bars.size(); ++i) {
        bars[i] = std::max(bars[i], bars[i - 1] * kMonstercatDecay);
    }
    for (std::size_t i = bars.size() - 1; i-- > 0;) {
        bars[i] = std::max(bars[i], bars[i + 1] * kMonstercatDecay);
    }
}

void SpectrumAnalyzer::applyWaves(std::span<float> bars) noexcept
{
    if (bars.size() < 2) {
        return;
    }
    for (std::size_t i = 1; i < bars.size(); ++i) {
        bars[i] = std::max(bars[i], bars[i - 1] * kWavesDecay);
    }
    for (std::size_t i = bars.size() - 1; i-- > 0;) {
        bars[i] = std::max(bars[i], bars[i + 1] * kWavesDecay);
    }
    // Gentle 3-tap ripple blend to smooth sharp ridge peaks into wave crests.
    float prev = bars[0];
    for (std::size_t i = 1; i + 1 < bars.size(); ++i) {
        const float cur = bars[i];
        bars[i] = std::clamp(0.2f * prev + 0.6f * cur + 0.2f * bars[i + 1], 0.0f, 1.0f);
        prev = cur;
    }
}

std::span<const float> SpectrumAnalyzer::computeFrame() noexcept
{
    switch (m_options.channelMode) {
    case ChannelMode::Stereo:
        analyzeChannel(MonoSelect::Left, 0);
        analyzeChannel(MonoSelect::Right, m_channelBars);
        break;
    case ChannelMode::MonoAverage:
        analyzeChannel(MonoSelect::Average, 0);
        break;
    case ChannelMode::MonoLeft:
        analyzeChannel(MonoSelect::Left, 0);
        break;
    case ChannelMode::MonoRight:
        analyzeChannel(MonoSelect::Right, 0);
        break;
    }

    const std::size_t totalBars = m_rawBars.size();
    float rawMax = 0.0f;
    for (std::size_t i = 0; i < totalBars; ++i) {
        rawMax = std::max(rawMax, m_rawBars[i]);
    }

    const float fixedGain = static_cast<float>(m_options.sensitivity) / 100.0f;
    const float activeGain = m_options.autosens ? m_gain : fixedGain;

    for (std::size_t i = 0; i < totalBars; ++i) {
        const float scaled = m_rawBars[i] * activeGain;
        m_workBars[i] = std::isfinite(scaled) ? std::clamp(scaled, 0.0f, 1.0f) : 0.0f;
    }

    if (m_options.autosens && rawMax > kAutoSensSignalFloor) {
        const float unclippedPeak = rawMax * m_gain;
        if (unclippedPeak > 0.95f) {
            const float targetGain = 0.88f / rawMax;
            m_gain += (targetGain - m_gain) * m_autoDuckAlpha;
        } else if (unclippedPeak < 0.70f) {
            const float targetGain = 0.85f / rawMax;
            m_gain += (targetGain - m_gain) * m_autoBoostAlpha;
        }
        m_gain = std::clamp(m_gain, kMinAutoGain, kMaxAutoGain);
    }

    const bool useNoiseReduction = (m_options.noiseReduction > 0);
    for (std::size_t i = 0; i < totalBars; ++i) {
        float val = m_workBars[i];
        if (useNoiseReduction) {
            if (val >= m_peakBars[i]) {
                m_peakBars[i] = val;
                m_fallTime[i] = 0.0f;
            } else {
                m_fallTime[i] += m_frameDt;
                const float t = m_fallTime[i];
                const float fell = m_peakBars[i] * (1.0f - m_gravity * t * t);
                if (fell > val) {
                    val = fell;
                } else {
                    m_peakBars[i] = val;
                    m_fallTime[i] = 0.0f;
                }
            }

            val = m_integralBars[i] * m_integralAlpha + val * (1.0f - m_integralAlpha);
            if (val < kSilenceEpsilon) {
                val = 0.0f;
            }
            m_integralBars[i] = val;
        } else {
            m_peakBars[i] = val;
            m_fallTime[i] = 0.0f;
            m_integralBars[i] = val;
        }
        m_workBars[i] = std::clamp(val, 0.0f, 1.0f);
    }

    if (m_options.monstercat) {
        if (m_options.channelMode == ChannelMode::Stereo) {
            applyMonstercat(std::span<float>(m_workBars.data(), m_channelBars));
            applyMonstercat(std::span<float>(m_workBars.data() + m_channelBars, m_channelBars));
        } else {
            applyMonstercat(std::span<float>(m_workBars.data(), totalBars));
        }
    }

    if (m_options.waves) {
        if (m_options.channelMode == ChannelMode::Stereo) {
            applyWaves(std::span<float>(m_workBars.data(), m_channelBars));
            applyWaves(std::span<float>(m_workBars.data() + m_channelBars, m_channelBars));
        } else {
            applyWaves(std::span<float>(m_workBars.data(), totalBars));
        }
    }

    if (m_options.reverse) {
        std::reverse(m_workBars.begin(), m_workBars.end());
    }

    const float retain = m_extraAlpha;
    const float blend = 1.0f - retain;
    for (std::size_t i = 0; i < totalBars; ++i) {
        float out = (retain > 0.0f) ? (m_outputBars[i] * retain + m_workBars[i] * blend) : m_workBars[i];
        if (!std::isfinite(out) || out < kSilenceEpsilon) {
            out = 0.0f;
        } else if (out > 1.0f) {
            out = 1.0f;
        }
        m_outputBars[i] = out;
    }

    return m_outputBars;
}

} // namespace PhosphorAudio
