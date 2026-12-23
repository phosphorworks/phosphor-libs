// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/AudioRingBuffer.h>
#include <PhosphorAudio/SpectrumAnalyzer.h>

#include <QTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numbers>
#include <span>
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

using PhosphorAudio::AudioRingBuffer;
using PhosphorAudio::ChannelMode;
using PhosphorAudio::SpectrumAnalyzer;
using PhosphorAudio::SpectrumOptions;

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

std::vector<float> makeStereoSignal(std::size_t frames, std::uint32_t sampleRate)
{
    std::vector<float> buf(frames * 2, 0.0f);
    const double twoPi = 2.0 * std::numbers::pi_v<double>;
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sampleRate);
        buf[i * 2] = static_cast<float>(0.4 * std::sin(twoPi * 220.0 * t) + 0.3 * std::sin(twoPi * 1760.0 * t));
        buf[i * 2 + 1] = static_cast<float>(0.4 * std::sin(twoPi * 330.0 * t) + 0.3 * std::sin(twoPi * 3520.0 * t));
    }
    return buf;
}

} // namespace

class TestAudioBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void benchmarkPipeline_64Bars_Stereo_48kHz()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.channelMode = ChannelMode::Stereo;
        opts.monstercat = true;
        opts.extraSmoothing = 0.5;

        AudioRingBuffer ring;
        SpectrumAnalyzer analyzer(opts, 48000);
        const auto pcm = makeStereoSignal(800, 48000);
        std::array<float, 2048> scratch{};

        // Warm up.
        (void)ring.pushInterleavedStereo(pcm);
        const std::size_t warm = ring.popInterleavedStereo(scratch);
        analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), warm * 2));
        (void)analyzer.computeFrame();

        // Verify zero steady-state allocations outside QBENCHMARK's harness.
        double sink = 0.0;
        std::size_t steadyAllocs = 0;
        {
            ScopedAllocationCounter counter;
            for (int i = 0; i < 64; ++i) {
                (void)ring.pushInterleavedStereo(pcm);
                const std::size_t frames = ring.popInterleavedStereo(scratch);
                analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), frames * 2));
                const auto bars = analyzer.computeFrame();
                sink += static_cast<double>(bars[0] + bars[63]);
            }
            steadyAllocs = counter.stop();
        }
#if !defined(PHOSPHOR_AUDIO_SANITIZER)
        QCOMPARE(steadyAllocs, static_cast<std::size_t>(0));
#else
        Q_UNUSED(steadyAllocs);
#endif

        QBENCHMARK {
            (void)ring.pushInterleavedStereo(pcm);
            const std::size_t frames = ring.popInterleavedStereo(scratch);
            analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), frames * 2));
            const auto bars = analyzer.computeFrame();
            sink += static_cast<double>(bars[0] + bars[63]);
        }

        QVERIFY(sink >= 0.0);
        QCOMPARE(analyzer.spectrumSpan().size(), static_cast<std::size_t>(64));
    }

    void benchmarkPipeline_64Bars_Mono_48kHz()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.channelMode = ChannelMode::MonoAverage;
        opts.extraSmoothing = 0.5;

        AudioRingBuffer ring;
        SpectrumAnalyzer analyzer(opts, 48000);
        const auto pcm = makeStereoSignal(800, 48000);
        std::array<float, 2048> scratch{};

        (void)ring.pushInterleavedStereo(pcm);
        const std::size_t warm = ring.popInterleavedStereo(scratch);
        analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), warm * 2));
        (void)analyzer.computeFrame();

        double sink = 0.0;
        QBENCHMARK {
            (void)ring.pushInterleavedStereo(pcm);
            const std::size_t frames = ring.popInterleavedStereo(scratch);
            analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), frames * 2));
            const auto bars = analyzer.computeFrame();
            sink += static_cast<double>(bars[0] + bars[63]);
        }
        QVERIFY(sink >= 0.0);
    }

    void benchmarkPipeline_256Bars_Stereo_48kHz()
    {
        SpectrumOptions opts;
        opts.barCount = 256;
        opts.channelMode = ChannelMode::Stereo;
        opts.extraSmoothing = 0.5;

        AudioRingBuffer ring;
        SpectrumAnalyzer analyzer(opts, 48000);
        const auto pcm = makeStereoSignal(800, 48000);
        std::array<float, 2048> scratch{};

        (void)ring.pushInterleavedStereo(pcm);
        const std::size_t warm = ring.popInterleavedStereo(scratch);
        analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), warm * 2));
        (void)analyzer.computeFrame();

        double sink = 0.0;
        QBENCHMARK {
            (void)ring.pushInterleavedStereo(pcm);
            const std::size_t frames = ring.popInterleavedStereo(scratch);
            analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), frames * 2));
            const auto bars = analyzer.computeFrame();
            sink += static_cast<double>(bars[0] + bars[255]);
        }
        QVERIFY(sink >= 0.0);
        QCOMPARE(analyzer.spectrumSpan().size(), static_cast<std::size_t>(256));
    }

    void benchmarkPipeline_64Bars_Stereo_96kHz()
    {
        SpectrumOptions opts;
        opts.barCount = 64;
        opts.channelMode = ChannelMode::Stereo;
        opts.extraSmoothing = 0.5;

        AudioRingBuffer ring;
        SpectrumAnalyzer analyzer(opts, 96000);
        const auto pcm = makeStereoSignal(1600, 96000);
        std::array<float, 4096> scratch{};

        (void)ring.pushInterleavedStereo(pcm);
        const std::size_t warm = ring.popInterleavedStereo(scratch);
        analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), warm * 2));
        (void)analyzer.computeFrame();

        double sink = 0.0;
        QBENCHMARK {
            (void)ring.pushInterleavedStereo(pcm);
            const std::size_t frames = ring.popInterleavedStereo(scratch);
            analyzer.pushInterleavedStereo(std::span<const float>(scratch.data(), frames * 2));
            const auto bars = analyzer.computeFrame();
            sink += static_cast<double>(bars[0] + bars[63]);
        }
        QVERIFY(sink >= 0.0);
        QCOMPARE(analyzer.fftSize(), static_cast<std::size_t>(4096));
    }
};

QTEST_MAIN(TestAudioBenchmark)

#include "test_audio_benchmark.moc"
