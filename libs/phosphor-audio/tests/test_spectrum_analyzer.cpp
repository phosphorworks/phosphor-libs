// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/AudioDefaults.h>
#include <PhosphorAudio/AudioRingBuffer.h>
#include <PhosphorAudio/SpectrumAnalyzer.h>

#include <QTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <numbers>
#include <span>
#include <thread>
#include <vector>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_AUDIO_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PHOSPHOR_AUDIO_SANITIZER 1
#endif
#endif

namespace {

thread_local bool g_countAllocations = false;
thread_local std::size_t g_allocationCount = 0;

} // namespace

#if !defined(PHOSPHOR_AUDIO_SANITIZER)
// Tracks global operator new allocations on the current thread across this
// test binary and libPhosphorAudio.so. Calls std::abort() on allocation
// failure because this repository builds with -fno-exceptions.
__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocationCount;
    }
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size, std::align_val_t alignment)
{
    if (g_countAllocations) {
        ++g_allocationCount;
    }
    const std::size_t align = std::max(static_cast<std::size_t>(alignment), alignof(void*));
    const std::size_t paddedSize = ((size == 0 ? 1 : size) + align - 1) & ~(align - 1);
    if (void* p = std::aligned_alloc(align, paddedSize)) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::align_val_t) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    std::free(ptr);
}
#endif

using namespace PhosphorAudio;

namespace {

struct ScopedAllocationCounter
{
    ScopedAllocationCounter() noexcept
    {
        g_allocationCount = 0;
        g_countAllocations = true;
    }

    ~ScopedAllocationCounter() noexcept
    {
        g_countAllocations = false;
    }

    std::size_t stop() noexcept
    {
        g_countAllocations = false;
        return g_allocationCount;
    }
};

std::vector<float> makeInterleavedSine(std::size_t frames, std::uint32_t sampleRate, double leftHz, float leftAmp,
                                       double rightHz, float rightAmp, std::size_t frameOffset = 0)
{
    std::vector<float> buf(frames * 2, 0.0f);
    const double twoPi = 2.0 * std::numbers::pi_v<double>;
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(frameOffset + i) / static_cast<double>(sampleRate);
        buf[i * 2] = (leftHz > 0.0) ? static_cast<float>(leftAmp * std::sin(twoPi * leftHz * t)) : 0.0f;
        buf[i * 2 + 1] = (rightHz > 0.0) ? static_cast<float>(rightAmp * std::sin(twoPi * rightHz * t)) : 0.0f;
    }
    return buf;
}

std::size_t expectedLogBand(double freqHz, double lowHz, double highHz, std::size_t bandCount)
{
    const double norm = std::log(freqHz / lowHz) / std::log(highHz / lowHz);
    const double scaled = std::clamp(norm * static_cast<double>(bandCount), 0.0, static_cast<double>(bandCount - 1));
    return static_cast<std::size_t>(std::floor(scaled));
}

std::size_t argMax(std::span<const float> values)
{
    std::size_t bestIdx = 0;
    float bestVal = -1.0f;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i] > bestVal) {
            bestVal = values[i];
            bestIdx = i;
        }
    }
    return bestIdx;
}

} // namespace

class TestSpectrumAnalyzer : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testFftSizeBySampleRate()
    {
        SpectrumAnalyzer analyzer;
        SpectrumOptions opts;

        analyzer.configure(opts, 44100);
        QCOMPARE(analyzer.sampleRate(), 44100U);
        QCOMPARE(analyzer.fftSize(), static_cast<std::size_t>(2048));

        analyzer.configure(opts, 48000);
        QCOMPARE(analyzer.sampleRate(), 48000U);
        QCOMPARE(analyzer.fftSize(), static_cast<std::size_t>(2048));

        analyzer.configure(opts, 96000);
        QCOMPARE(analyzer.sampleRate(), 96000U);
        QCOMPARE(analyzer.fftSize(), static_cast<std::size_t>(4096));

        analyzer.configure(opts, 0);
        QCOMPARE(analyzer.sampleRate(), SpectrumAnalyzer::kDefaultSampleRate);
        QCOMPARE(analyzer.fftSize(), static_cast<std::size_t>(2048));
    }

    void testPureSineFrequencyAccuracy()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.channelMode = ChannelMode::MonoAverage;
        opts.autosens = false;
        opts.sensitivity = 100;
        opts.noiseReduction = 0;
        opts.extraSmoothing = 0.0;
        opts.lowerCutoffHz = 50;
        opts.higherCutoffHz = 10000;

        constexpr std::array<double, 3> kTestFreqs = {150.0, 1000.0, 5000.0};
        constexpr std::array<std::uint32_t, 2> kRates = {48000U, 96000U};

        for (const std::uint32_t rate : kRates) {
            SpectrumAnalyzer analyzer(opts, rate);
            for (const double freq : kTestFreqs) {
                analyzer.reset();
                const auto pcm = makeInterleavedSine(analyzer.fftSize(), rate, freq, 0.8f, freq, 0.8f);
                analyzer.pushInterleavedStereo(pcm);
                const auto bars = analyzer.computeFrame();
                QCOMPARE(bars.size(), static_cast<std::size_t>(64));

                const std::size_t peakIdx = argMax(bars);
                const std::size_t wantIdx = expectedLogBand(freq, opts.lowerCutoffHz, opts.higherCutoffHz, 64);
                const std::size_t dist = (peakIdx > wantIdx) ? (peakIdx - wantIdx) : (wantIdx - peakIdx);
                QVERIFY2(dist <= 1,
                         qPrintable(QStringLiteral("rate=%1 freq=%2 peak=%3 want=%4")
                                        .arg(rate)
                                        .arg(freq)
                                        .arg(peakIdx)
                                        .arg(wantIdx)));
                QVERIFY(bars[peakIdx] > 0.5f);

                // Distant bands must remain near zero.
                const std::size_t farIdx = (peakIdx < 32) ? 60U : 2U;
                QVERIFY(bars[farIdx] < 0.05f);
            }
        }
    }

    void testLogBandMonotonicityAndNoDeadGaps()
    {
        constexpr std::array<int, 3> kBarCounts = {16, 64, 256};

        for (const int barCount : kBarCounts) {
            SpectrumOptions opts;
            opts.barCount = barCount;
            opts.channelMode = ChannelMode::MonoAverage;
            opts.autosens = false;
            opts.sensitivity = 200;
            opts.noiseReduction = 0;
            opts.extraSmoothing = 0.0;
            opts.lowerCutoffHz = 50;
            opts.higherCutoffHz = 10000;

            SpectrumAnalyzer analyzer(opts, 48000);
            const std::size_t fftN = analyzer.fftSize();

            // Sweep a set of log-spaced tones and verify monotonic peak movement.
            constexpr std::array<double, 5> kSweepFreqs = {80.0, 250.0, 800.0, 2500.0, 7500.0};
            std::size_t prevPeak = 0;
            for (std::size_t idx = 0; idx < kSweepFreqs.size(); ++idx) {
                analyzer.reset();
                const auto pcm = makeInterleavedSine(fftN, 48000, kSweepFreqs[idx], 0.5f, kSweepFreqs[idx], 0.5f);
                analyzer.pushInterleavedStereo(pcm);
                const auto bars = analyzer.computeFrame();
                const std::size_t peak = argMax(bars);
                QVERIFY(bars[peak] > 0.2f);
                if (idx > 0) {
                    QVERIFY2(
                        peak > prevPeak,
                        qPrintable(
                            QStringLiteral("barCount=%1 prevPeak=%2 peak=%3").arg(barCount).arg(prevPeak).arg(peak)));
                }
                prevPeak = peak;
            }

            // Broadband excitation across every FFT bin in [lowerCutoffHz, higherCutoffHz]
            // must light every single band (zero permanently dead gaps).
            analyzer.reset();
            std::vector<float> broadband(fftN * 2, 0.0f);
            const double twoPiOverN = (2.0 * std::numbers::pi_v<double>) / static_cast<double>(fftN);
            const double binHz = 48000.0 / static_cast<double>(fftN);
            const auto firstBin = static_cast<std::size_t>(std::max(1.0, std::floor(opts.lowerCutoffHz / binHz)));
            const auto lastBin = static_cast<std::size_t>(std::ceil(opts.higherCutoffHz / binHz));
            for (std::size_t k = firstBin; k <= lastBin; ++k) {
                const double phase = static_cast<double>((k * 2654435761U) & 0xFFFFU) * 0.0001;
                for (std::size_t i = 0; i < fftN; ++i) {
                    const float s =
                        static_cast<float>(0.08 * std::sin(twoPiOverN * static_cast<double>(k * i) + phase));
                    broadband[i * 2] += s;
                    broadband[i * 2 + 1] += s;
                }
            }
            analyzer.pushInterleavedStereo(broadband);
            const auto bars = analyzer.computeFrame();
            QCOMPARE(bars.size(), static_cast<std::size_t>(barCount));
            for (std::size_t b = 0; b < bars.size(); ++b) {
                QVERIFY2(bars[b] > 0.01f,
                         qPrintable(QStringLiteral("Dead band %1 / %2 value=%3").arg(b).arg(barCount).arg(bars[b])));
                QVERIFY(bars[b] <= 1.0f);
            }
        }
    }

    void testStereoAndMonoChannelModes()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.autosens = false;
        opts.sensitivity = 100;
        opts.noiseReduction = 0;
        opts.extraSmoothing = 0.0;

        // Stereo: left-only sine excites first half [0..31], right half [32..63] stays 0.
        opts.channelMode = ChannelMode::Stereo;
        SpectrumAnalyzer stereo(opts, 48000);
        const auto leftOnly = makeInterleavedSine(2048, 48000, 1000.0, 0.8f, 0.0, 0.0f);
        stereo.pushInterleavedStereo(leftOnly);
        auto bars = stereo.computeFrame();
        const float leftHalfMax = *std::max_element(bars.begin(), bars.begin() + 32);
        const float rightHalfMax = *std::max_element(bars.begin() + 32, bars.end());
        QVERIFY(leftHalfMax > 0.5f);
        QCOMPARE(rightHalfMax, 0.0f);

        // Stereo: right-only sine excites second half [32..63], left half [0..31] stays 0.
        stereo.reset();
        const auto rightOnly = makeInterleavedSine(2048, 48000, 0.0, 0.0f, 1000.0, 0.8f);
        stereo.pushInterleavedStereo(rightOnly);
        bars = stereo.computeFrame();
        QCOMPARE(*std::max_element(bars.begin(), bars.begin() + 32), 0.0f);
        QVERIFY(*std::max_element(bars.begin() + 32, bars.end()) > 0.5f);

        // MonoLeft sees left-only, ignores right-only.
        opts.channelMode = ChannelMode::MonoLeft;
        SpectrumAnalyzer monoLeft(opts, 48000);
        monoLeft.pushInterleavedStereo(rightOnly);
        auto monoLeftSilent = monoLeft.computeFrame();
        QCOMPARE(*std::max_element(monoLeftSilent.begin(), monoLeftSilent.end()), 0.0f);
        monoLeft.pushInterleavedStereo(leftOnly);
        auto monoLeftActive = monoLeft.computeFrame();
        QVERIFY(*std::max_element(monoLeftActive.begin(), monoLeftActive.end()) > 0.5f);

        // MonoRight sees right-only, ignores left-only.
        opts.channelMode = ChannelMode::MonoRight;
        SpectrumAnalyzer monoRight(opts, 48000);
        monoRight.pushInterleavedStereo(leftOnly);
        auto monoRightSilent = monoRight.computeFrame();
        QCOMPARE(*std::max_element(monoRightSilent.begin(), monoRightSilent.end()), 0.0f);
        monoRight.pushInterleavedStereo(rightOnly);
        auto monoRightActive = monoRight.computeFrame();
        QVERIFY(*std::max_element(monoRightActive.begin(), monoRightActive.end()) > 0.5f);

        // MonoAverage averages L and R (half amplitude when only one channel is active).
        opts.channelMode = ChannelMode::MonoAverage;
        SpectrumAnalyzer monoAvg(opts, 48000);
        monoAvg.pushInterleavedStereo(leftOnly);
        const auto singleChannelBars = monoAvg.computeFrame();
        const float singleChannelPeak = *std::max_element(singleChannelBars.begin(), singleChannelBars.end());
        monoAvg.reset();
        const auto both = makeInterleavedSine(2048, 48000, 1000.0, 0.8f, 1000.0, 0.8f);
        monoAvg.pushInterleavedStereo(both);
        const auto bothChannelBars = monoAvg.computeFrame();
        const float bothChannelPeak = *std::max_element(bothChannelBars.begin(), bothChannelBars.end());
        QVERIFY(singleChannelPeak > 0.25f);
        QVERIFY(bothChannelPeak > singleChannelPeak * 1.5f);
    }

    void testReverseMonstercatAndWavesFilters()
    {
        SpectrumOptions base;
        base.barCount = 64;
        base.channelMode = ChannelMode::MonoAverage;
        base.autosens = false;
        base.sensitivity = 100;
        base.noiseReduction = 0;
        base.extraSmoothing = 0.0;

        const auto pcm = makeInterleavedSine(2048, 48000, 1000.0, 0.8f, 1000.0, 0.8f);

        SpectrumAnalyzer normal(base, 48000);
        normal.pushInterleavedStereo(pcm);
        const auto normalBars = normal.computeFrame();
        const std::size_t normalPeak = argMax(normalBars);

        // Reverse mirrors the bar indices.
        SpectrumOptions revOpts = base;
        revOpts.reverse = true;
        SpectrumAnalyzer reversed(revOpts, 48000);
        reversed.pushInterleavedStereo(pcm);
        const auto revBars = reversed.computeFrame();
        QCOMPARE(argMax(revBars), (normalBars.size() - 1) - normalPeak);

        // Monstercat lifts neighboring bars around a narrow tone peak.
        SpectrumOptions mcOpts = base;
        mcOpts.monstercat = true;
        SpectrumAnalyzer mc(mcOpts, 48000);
        mc.pushInterleavedStereo(pcm);
        const auto mcBars = mc.computeFrame();
        QVERIFY(normalPeak >= 3 && normalPeak + 3 < mcBars.size());
        QVERIFY(mcBars[normalPeak + 2] > normalBars[normalPeak + 2] + 0.1f);
        QVERIFY(mcBars[normalPeak - 2] > normalBars[normalPeak - 2] + 0.1f);

        // Waves spreads energy more broadly across neighbors than raw or monstercat.
        SpectrumOptions waveOpts = base;
        waveOpts.waves = true;
        SpectrumAnalyzer waves(waveOpts, 48000);
        waves.pushInterleavedStereo(pcm);
        const auto waveBars = waves.computeFrame();
        QVERIFY(normalPeak >= 5 && normalPeak + 5 < waveBars.size());
        QVERIFY(waveBars[normalPeak + 4] > normalBars[normalPeak + 4] + 0.1f);
        QVERIFY(waveBars[normalPeak + 4] > mcBars[normalPeak + 4]);
    }

    void testAutosensConvergenceAndFixedSensitivity()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.framerate = 60;
        opts.channelMode = ChannelMode::MonoAverage;
        opts.autosens = true;
        opts.sensitivity = 100;
        opts.noiseReduction = 0;
        opts.extraSmoothing = 0.0;

        // Quiet signal: autosens boosts into usable [0.65, 1.0] range.
        SpectrumAnalyzer quietAnalyzer(opts, 48000);
        const auto quietPcm = makeInterleavedSine(2048, 48000, 1000.0, 0.05f, 1000.0, 0.05f);
        quietAnalyzer.pushInterleavedStereo(quietPcm);
        const auto initialQuietBars = quietAnalyzer.computeFrame();
        const float initialQuietPeak = *std::max_element(initialQuietBars.begin(), initialQuietBars.end());
        float finalQuietPeak = initialQuietPeak;
        for (int f = 0; f < 180; ++f) {
            const auto bars = quietAnalyzer.computeFrame();
            finalQuietPeak = *std::max_element(bars.begin(), bars.end());
        }
        QVERIFY(initialQuietPeak < 0.2f);
        QVERIFY2(finalQuietPeak >= 0.65f && finalQuietPeak <= 1.0f,
                 qPrintable(QStringLiteral("finalQuietPeak=%1").arg(finalQuietPeak)));

        // Very loud signal: autosens ducks from clipping 1.0 back into [0.70, 0.99].
        SpectrumAnalyzer loudAnalyzer(opts, 48000);
        const auto loudPcm = makeInterleavedSine(2048, 48000, 1000.0, 4.0f, 1000.0, 4.0f);
        loudAnalyzer.pushInterleavedStereo(loudPcm);
        const auto initialLoudBars = loudAnalyzer.computeFrame();
        const float initialLoudPeak = *std::max_element(initialLoudBars.begin(), initialLoudBars.end());
        float finalLoudPeak = initialLoudPeak;
        for (int f = 0; f < 90; ++f) {
            const auto bars = loudAnalyzer.computeFrame();
            finalLoudPeak = *std::max_element(bars.begin(), bars.end());
        }
        QCOMPARE(initialLoudPeak, 1.0f);
        QVERIFY2(finalLoudPeak >= 0.70f && finalLoudPeak < 0.99f,
                 qPrintable(QStringLiteral("finalLoudPeak=%1").arg(finalLoudPeak)));

        // Fixed gain (autosens == false) scales proportionally with sensitivity.
        opts.autosens = false;
        opts.sensitivity = 100;
        SpectrumAnalyzer fixed100(opts, 48000);
        const auto midPcm = makeInterleavedSine(2048, 48000, 1000.0, 0.2f, 1000.0, 0.2f);
        fixed100.pushInterleavedStereo(midPcm);
        const auto fixed100Bars = fixed100.computeFrame();
        const float peak100 = *std::max_element(fixed100Bars.begin(), fixed100Bars.end());

        opts.sensitivity = 200;
        SpectrumAnalyzer fixed200(opts, 48000);
        fixed200.pushInterleavedStereo(midPcm);
        const auto fixed200Bars = fixed200.computeFrame();
        const float peak200 = *std::max_element(fixed200Bars.begin(), fixed200Bars.end());
        QVERIFY(peak100 > 0.1f);
        QVERIFY(std::abs(peak200 - peak100 * 2.0f) < 0.02f);
    }

    void testSmoothingSilenceDecayAndNanSanitization()
    {
        SpectrumOptions fastOpts;
        fastOpts.barCount = 64;
        fastOpts.channelMode = ChannelMode::MonoAverage;
        fastOpts.autosens = false;
        fastOpts.sensitivity = 100;
        fastOpts.noiseReduction = 10;
        fastOpts.extraSmoothing = 0.0;

        SpectrumOptions slowOpts = fastOpts;
        slowOpts.noiseReduction = 90;
        slowOpts.extraSmoothing = 0.75;

        const auto tone = makeInterleavedSine(2048, 48000, 1000.0, 0.8f, 1000.0, 0.8f);
        const std::vector<float> silence(2048 * 2, 0.0f);

        SpectrumAnalyzer fast(fastOpts, 48000);
        SpectrumAnalyzer slow(slowOpts, 48000);
        fast.pushInterleavedStereo(tone);
        slow.pushInterleavedStereo(tone);
        const auto fastStep1Bars = fast.computeFrame();
        const auto slowStep1Bars = slow.computeFrame();
        const float fastStep1 = *std::max_element(fastStep1Bars.begin(), fastStep1Bars.end());
        const float slowStep1 = *std::max_element(slowStep1Bars.begin(), slowStep1Bars.end());
        // Higher smoothing lags further behind an instantaneous impulse.
        QVERIFY(fastStep1 > slowStep1 * 2.0f);

        // Drive slow analyzer to steady level, then feed silence and verify exact 0.0f decay.
        for (int i = 0; i < 40; ++i) {
            (void)slow.computeFrame();
        }
        slow.pushInterleavedStereo(silence);
        for (int i = 0; i < 300; ++i) {
            (void)slow.computeFrame();
        }
        for (const float v : slow.spectrumSpan()) {
            QCOMPARE(v, 0.0f);
        }

        // Non-finite samples (NaN, +Inf, -Inf) are sanitized to 0.0f and never poison output.
        std::vector<float> poison(2048 * 2, 0.0f);
        poison[0] = std::numeric_limits<float>::quiet_NaN();
        poison[1] = std::numeric_limits<float>::infinity();
        poison[2] = -std::numeric_limits<float>::infinity();
        poison[3] = std::numeric_limits<float>::signaling_NaN();
        fast.reset();
        fast.pushInterleavedStereo(poison);
        const auto safeBars = fast.computeFrame();
        for (const float v : safeBars) {
            QVERIFY(std::isfinite(v));
            QCOMPARE(v, 0.0f);
        }

        // Extreme finite floats at a low sample rate (Nyquist inside higherCutoffHz,
        // so DC and Nyquist bins can overflow float accumulation) must still yield
        // finite [0.0f, 1.0f] bars.
        SpectrumOptions extremeOpts;
        extremeOpts.barCount = 64;
        extremeOpts.channelMode = ChannelMode::MonoAverage;
        extremeOpts.higherCutoffHz = 20000;
        extremeOpts.noiseReduction = 0;
        extremeOpts.extraSmoothing = 0.0;
        SpectrumAnalyzer extreme(extremeOpts, 32000);
        std::vector<float> extremePcm(2048 * 2, 0.0f);
        for (std::size_t i = 0; i < 2048; ++i) {
            const float v = (i % 2 == 0) ? 1e38f : -1e38f;
            extremePcm[i * 2] = v;
            extremePcm[i * 2 + 1] = 1e38f;
        }
        extreme.pushInterleavedStereo(extremePcm);
        const auto extremeBars = extreme.computeFrame();
        QCOMPARE(extremeBars.size(), static_cast<std::size_t>(64));
        for (const float v : extremeBars) {
            QVERIFY(std::isfinite(v));
            QVERIFY(v >= 0.0f && v <= 1.0f);
        }
    }

    void testAudioRingBufferWrapOverflowAndConcurrency()
    {
        // Small power-of-two ring to force frequent wrap-around and overflow.
        AudioRingBuffer ring(8);
        QCOMPARE(ring.capacityFrames(), static_cast<std::size_t>(8));
        QCOMPARE(ring.availableFrames(), static_cast<std::size_t>(0));
        QCOMPARE(ring.droppedFrames(), static_cast<std::uint64_t>(0));

        // Push 6 frames (12 floats), pop 4, push 6 (wraps across end), pop 8.
        std::array<float, 12> batch1{};
        for (std::size_t i = 0; i < 6; ++i) {
            batch1[i * 2] = static_cast<float>(i + 1);
            batch1[i * 2 + 1] = -static_cast<float>(i + 1);
        }
        QCOMPARE(ring.pushInterleavedStereo(batch1), static_cast<std::size_t>(6));
        QCOMPARE(ring.availableFrames(), static_cast<std::size_t>(6));

        std::array<float, 8> out4{};
        QCOMPARE(ring.popInterleavedStereo(out4), static_cast<std::size_t>(4));
        QCOMPARE(out4[0], 1.0f);
        QCOMPARE(out4[1], -1.0f);
        QCOMPARE(out4[6], 4.0f);
        QCOMPARE(out4[7], -4.0f);
        QCOMPARE(ring.availableFrames(), static_cast<std::size_t>(2));

        // Push 6 more frames -> wraps around end of 8-frame storage.
        std::array<float, 12> batch2{};
        for (std::size_t i = 0; i < 6; ++i) {
            batch2[i * 2] = static_cast<float>(i + 10);
            batch2[i * 2 + 1] = -static_cast<float>(i + 10);
        }
        QCOMPARE(ring.pushInterleavedStereo(batch2), static_cast<std::size_t>(6));
        QCOMPARE(ring.availableFrames(), static_cast<std::size_t>(8));

        // Pushing 3 frames into a full ring drops all 3 without blocking.
        std::array<float, 6> overflowBatch = {99.0f, -99.0f, 98.0f, -98.0f, 97.0f, -97.0f};
        QCOMPARE(ring.pushInterleavedStereo(overflowBatch), static_cast<std::size_t>(0));
        QCOMPARE(ring.droppedFrames(), static_cast<std::uint64_t>(3));

        // Verify FIFO contents survived wrap-around intact.
        std::array<float, 16> out8{};
        QCOMPARE(ring.popInterleavedStereo(out8), static_cast<std::size_t>(8));
        QCOMPARE(out8[0], 5.0f);
        QCOMPARE(out8[2], 6.0f);
        QCOMPARE(out8[4], 10.0f);
        QCOMPARE(out8[14], 15.0f);
        QCOMPARE(ring.availableFrames(), static_cast<std::size_t>(0));

        ring.clear();
        QCOMPARE(ring.droppedFrames(), static_cast<std::uint64_t>(0));

        // Concurrent SPSC producer/consumer stress test: verify monotonic FIFO order.
        AudioRingBuffer stressRing(1024);
        constexpr std::size_t kTotalFrames = 65536;
        std::atomic<bool> producerDone{false};

        std::thread producer([&]() {
            std::array<float, 128> chunk{};
            std::size_t sent = 0;
            while (sent < kTotalFrames) {
                const std::size_t count = std::min<std::size_t>(64, kTotalFrames - sent);
                for (std::size_t i = 0; i < count; ++i) {
                    const float marker = static_cast<float>(sent + i);
                    chunk[i * 2] = marker;
                    chunk[i * 2 + 1] = marker + 0.5f;
                }
                const std::size_t written =
                    stressRing.pushInterleavedStereo(std::span<const float>(chunk.data(), count * 2));
                if (written < count) {
                    // Retry remaining frames after yielding (testing exact lossless SPSC transfer).
                    sent += written;
                    std::this_thread::yield();
                } else {
                    sent += written;
                }
            }
            producerDone.store(true, std::memory_order_release);
        });

        std::array<float, 96> recvChunk{};
        std::size_t received = 0;
        bool orderOk = true;
        float lastMarker = -1.0f;
        while (!producerDone.load(std::memory_order_acquire) || stressRing.availableFrames() > 0) {
            const std::size_t n = stressRing.popInterleavedStereo(recvChunk);
            for (std::size_t i = 0; i < n; ++i) {
                const float l = recvChunk[i * 2];
                const float r = recvChunk[i * 2 + 1];
                if (l <= lastMarker || r != l + 0.5f) {
                    orderOk = false;
                }
                lastMarker = l;
            }
            received += n;
            if (n == 0) {
                std::this_thread::yield();
            }
        }
        producer.join();

        QVERIFY(orderOk);
        QCOMPARE(received, kTotalFrames);
        QCOMPARE(stressRing.availableFrames(), static_cast<std::size_t>(0));
    }

    void testSteadyStateZeroHeapAllocations()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.channelMode = ChannelMode::Stereo;
        opts.autosens = true;
        opts.noiseReduction = 77;
        opts.monstercat = true;
        opts.waves = true;
        opts.reverse = true;
        opts.extraSmoothing = 0.5;

#if !defined(PHOSPHOR_AUDIO_SANITIZER)
        // Positive control: confirm global operator new interposition observes
        // initial table/buffer allocations inside libPhosphorAudio.so.
        {
            ScopedAllocationCounter counter;
            SpectrumAnalyzer probe(opts, 96000);
            const std::size_t allocs = counter.stop();
            QVERIFY(allocs > 0U);
        }
#endif

        AudioRingBuffer ring;
        SpectrumAnalyzer analyzer(opts, 48000);
        const auto pcmBlock = makeInterleavedSine(512, 48000, 440.0, 0.6f, 880.0, 0.5f);
        std::array<float, 2048> drainScratch{};

        // Warm up one frame before measuring steady state.
        (void)ring.pushInterleavedStereo(pcmBlock);
        const std::size_t warmFrames = ring.popInterleavedStereo(drainScratch);
        analyzer.pushInterleavedStereo(std::span<const float>(drainScratch.data(), warmFrames * 2));
        (void)analyzer.computeFrame();

        std::size_t steadyAllocs = 0;
        double sink = 0.0;
        {
            ScopedAllocationCounter counter;
            for (int frame = 0; frame < 250; ++frame) {
                (void)ring.pushInterleavedStereo(pcmBlock);
                while (true) {
                    const std::size_t popped = ring.popInterleavedStereo(drainScratch);
                    if (popped == 0) {
                        break;
                    }
                    analyzer.pushInterleavedStereo(std::span<const float>(drainScratch.data(), popped * 2));
                }
                const auto bars = analyzer.computeFrame();
                sink += static_cast<double>(bars[0] + bars[bars.size() - 1]);
            }
            steadyAllocs = counter.stop();
        }

        QVERIFY(sink >= 0.0);
        QCOMPARE(analyzer.spectrumSpan().size(), static_cast<std::size_t>(64));
#if !defined(PHOSPHOR_AUDIO_SANITIZER)
        QCOMPARE(steadyAllocs, static_cast<std::size_t>(0));
#else
        Q_UNUSED(steadyAllocs);
#endif
    }
};

QTEST_MAIN(TestSpectrumAnalyzer)

#include "test_spectrum_analyzer.moc"
