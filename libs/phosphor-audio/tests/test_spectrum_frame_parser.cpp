// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/SpectrumFrameParser.h>

#include <QTest>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#if defined(__SANITIZE_ADDRESS__)
#define PHOSPHOR_AUDIO_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PHOSPHOR_AUDIO_ASAN 1
#endif
#endif

namespace {

std::atomic<bool> g_countAllocations{false};
std::atomic<size_t> g_allocationCount{0};

} // namespace

#if !defined(PHOSPHOR_AUDIO_ASAN)
// Tracks global operator new allocations across this test binary and
// libPhosphorAudio.so. Calls std::abort() on allocation failure because this
// repository builds with -fno-exceptions.
__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size)
{
    if (g_countAllocations.load(std::memory_order_relaxed)) {
        g_allocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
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
#endif

using namespace PhosphorAudio;

namespace {

struct ScopedAllocationCounter
{
    ScopedAllocationCounter()
    {
        g_allocationCount.store(0, std::memory_order_relaxed);
        g_countAllocations.store(true, std::memory_order_release);
    }

    ~ScopedAllocationCounter()
    {
        g_countAllocations.store(false, std::memory_order_release);
    }

    size_t stop() noexcept
    {
        g_countAllocations.store(false, std::memory_order_release);
        return g_allocationCount.load(std::memory_order_acquire);
    }
};

} // namespace

class TestSpectrumFrameParser : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testParseAsciiLineEdgeCases()
    {
        std::array<float, 8> out{};

        // Normal trailing-semicolon line with whitespace and clamping.
        size_t n = SpectrumFrameParser::parseAsciiLine("  0 ; 500 ; 1000 ; 1500 ; -25 ; +250 ; \r ", out);
        QCOMPARE(n, static_cast<size_t>(6));
        QCOMPARE(out[0], 0.0f);
        QCOMPARE(out[1], 0.5f);
        QCOMPARE(out[2], 1.0f);
        QCOMPARE(out[3], 1.0f);
        QCOMPARE(out[4], 0.0f);
        QCOMPARE(out[5], 0.25f);

        // Malformed tokens skipped while valid neighbors survive.
        n = SpectrumFrameParser::parseAsciiLine("abc;100;12x;+-5;++5;;99999999999999999999;200", out);
        QCOMPARE(n, static_cast<size_t>(2));
        QCOMPARE(out[0], 0.1f);
        QCOMPARE(out[1], 0.2f);

        // Empty / invalid range / empty output span fail closed.
        QCOMPARE(SpectrumFrameParser::parseAsciiLine("   \t\r\n  ", out), static_cast<size_t>(0));
        QCOMPARE(SpectrumFrameParser::parseAsciiLine("100;200;", out, 0), static_cast<size_t>(0));
        QCOMPARE(SpectrumFrameParser::parseAsciiLine("100;200;", out, -10), static_cast<size_t>(0));
        QCOMPARE(SpectrumFrameParser::parseAsciiLine("100;200;", std::span<float>{}), static_cast<size_t>(0));

        // Stops cleanly at outBars capacity.
        std::array<float, 2> smallOut{};
        n = SpectrumFrameParser::parseAsciiLine("100;200;300;400;", smallOut);
        QCOMPARE(n, static_cast<size_t>(2));
        QCOMPARE(smallOut[0], 0.1f);
        QCOMPARE(smallOut[1], 0.2f);
    }

    void testStreamingPartialChunksAndSmoothing()
    {
        SpectrumFrameParser parser;
        QVERIFY(parser.smoothedSpectrum().empty());

        // Split one frame across two chunks with an empty line ahead of it.
        QVERIFY(!parser.appendChunk("\n  \n1000;0;"));
        QVERIFY(!parser.nextFrame(0.5f));
        QVERIFY(parser.pendingBytes() > 0U);

        QVERIFY(!parser.appendChunk("500;\n0;1000;500;\n250;"));
        QVERIFY(parser.nextFrame(0.5f));
        auto s = parser.smoothedSpectrum();
        QCOMPARE(s.size(), static_cast<size_t>(3));
        QCOMPARE(s[0], 1.0f);
        QCOMPARE(s[1], 0.0f);
        QCOMPARE(s[2], 0.5f);

        // Second frame blends 50/50 with the first.
        QVERIFY(parser.nextFrame(0.5f));
        s = parser.smoothedSpectrum();
        QCOMPARE(s.size(), static_cast<size_t>(3));
        QCOMPARE(s[0], 0.5f);
        QCOMPARE(s[1], 0.5f);
        QCOMPARE(s[2], 0.5f);

        // No third complete frame yet, trailing "250;" remains buffered.
        QVERIFY(!parser.nextFrame(0.5f));
        QCOMPARE(parser.pendingBytes(), static_cast<size_t>(4));

        // Bar count change resets smoothing instead of blending mismatched lengths.
        QVERIFY(!parser.appendChunk("750;\n"));
        QVERIFY(parser.nextFrame(0.5f));
        s = parser.smoothedSpectrum();
        QCOMPARE(s.size(), static_cast<size_t>(2));
        QCOMPARE(s[0], 0.25f);
        QCOMPARE(s[1], 0.75f);

        // Non-finite retain factor degrades to 0 (no smoothing, no NaN).
        const std::array<float, 2> raw = {0.8f, 0.2f};
        s = parser.applyFrame(raw, std::numeric_limits<float>::quiet_NaN());
        QCOMPARE(s[0], 0.8f);
        QCOMPARE(s[1], 0.2f);

        // Non-finite and out-of-range bars are sanitized to [0.0, 1.0] in both
        // branches so EMA state is never poisoned by NaN or Inf.
        const std::array<float, 2> badBars = {std::numeric_limits<float>::quiet_NaN(),
                                              std::numeric_limits<float>::infinity()};
        s = parser.applyFrame(badBars, 0.5f);
        QCOMPARE(s[0], 0.4f);
        QCOMPARE(s[1], 0.1f);

        const std::array<float, 3> clampedBars = {-0.5f, 2.5f, -std::numeric_limits<float>::infinity()};
        s = parser.applyFrame(clampedBars, 0.0f);
        QCOMPARE(s.size(), static_cast<size_t>(3));
        QCOMPARE(s[0], 0.0f);
        QCOMPARE(s[1], 1.0f);
        QCOMPARE(s[2], 0.0f);

        // Self-aliasing smoothedSpectrum() into applyFrame() stays well-defined.
        s = parser.applyFrame(parser.smoothedSpectrum(), 0.0f);
        QCOMPARE(s.size(), static_cast<size_t>(3));
        QCOMPARE(s[0], 0.0f);
        QCOMPARE(s[1], 1.0f);
        QCOMPARE(s[2], 0.0f);

        // Invalid asciiMaxRange fails closed without consuming buffered lines.
        parser.reset();
        QVERIFY(!parser.appendChunk("100;200;\n"));
        QVERIFY(!parser.nextFrame(0.0f, 0));
        QVERIFY(parser.pendingBytes() > 0U);
        QVERIFY(parser.nextFrame(0.0f, 1000));
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<size_t>(2));
    }

    void testMoveAndReuseMovedFromWithNonZeroReadPos()
    {
        SpectrumFrameParser src;
        QVERIFY(!src.appendChunk("100;200;\n300;400;\n"));
        // Consumes line 1 and leaves m_readPos > 0 pointing at line 2.
        QVERIFY(src.nextFrame(0.0f));
        QVERIFY(src.pendingBytes() > 0U);

        SpectrumFrameParser moved(std::move(src));
        QCOMPARE(src.pendingBytes(), static_cast<size_t>(0));
        QVERIFY(src.smoothedSpectrum().empty());

        // Moved-to parser keeps the unread second frame intact.
        QVERIFY(moved.nextFrame(0.0f));
        QCOMPARE(moved.smoothedSpectrum()[0], 0.3f);
        QCOMPARE(moved.smoothedSpectrum()[1], 0.4f);

        // Moved-from parser is safely reusable without underflow or UB.
        QVERIFY(!src.appendChunk("500;600;\n"));
        QVERIFY(src.nextFrame(0.0f));
        QCOMPARE(src.smoothedSpectrum()[0], 0.5f);
        QCOMPARE(src.smoothedSpectrum()[1], 0.6f);

        // Move assignment also resets source invariants when m_readPos > 0.
        QVERIFY(!moved.appendChunk("700;800;\n900;1000;\n"));
        QVERIFY(moved.nextFrame(0.0f));
        QVERIFY(moved.pendingBytes() > 0U);

        src = std::move(moved);
        QCOMPARE(moved.pendingBytes(), static_cast<size_t>(0));
        QVERIFY(moved.smoothedSpectrum().empty());
        QVERIFY(src.nextFrame(0.0f));
        QCOMPARE(src.smoothedSpectrum()[0], 0.9f);
        QCOMPARE(src.smoothedSpectrum()[1], 1.0f);
    }

    void testOverflowTruncationKeepsNewestHalf()
    {
        SpectrumFrameParser parser;

        // Oversized single chunk > kMaxBufferBytes keeps newest kMaxBufferBytes / 2 bytes.
        std::string huge(SpectrumFrameParser::kMaxBufferBytes + 1024U, 'x');
        const std::string tail = "\n100;900;\n";
        huge.replace(huge.size() - tail.size(), tail.size(), tail);

        QVERIFY(parser.appendChunk(huge));
        QCOMPARE(parser.pendingBytes(), SpectrumFrameParser::kMaxBufferBytes / 2U);
        QVERIFY(parser.nextFrame(0.0f));
        auto s = parser.smoothedSpectrum();
        QCOMPARE(s.size(), static_cast<size_t>(2));
        QCOMPARE(s[0], 0.1f);
        QCOMPARE(s[1], 0.9f);

        // Incremental overflow (chunk < kMaxBufferBytes / 2 pushing total past
        // kMaxBufferBytes): an early sentinel frame is dropped and a frame split
        // across the old buffer tail and the new chunk survives intact.
        parser.reset();
        std::string fill(SpectrumFrameParser::kMaxBufferBytes - 4U, 'a');
        const std::string droppedSentinel = "\n999;999;\n";
        fill.replace(0U, droppedSentinel.size(), droppedSentinel);
        const std::string splitPrefix = "\n250;";
        fill.replace(fill.size() - splitPrefix.size(), splitPrefix.size(), splitPrefix);
        QVERIFY(!parser.appendChunk(fill));
        QVERIFY(parser.appendChunk("750;\n"));
        QCOMPARE(parser.pendingBytes(), SpectrumFrameParser::kMaxBufferBytes / 2U);
        QVERIFY(parser.nextFrame(0.0f));
        s = parser.smoothedSpectrum();
        QCOMPARE(s.size(), static_cast<size_t>(2));
        QCOMPARE(s[0], 0.25f);
        QCOMPARE(s[1], 0.75f);
        QVERIFY(!parser.nextFrame(0.0f));

        // Mid-sized chunk in [kMaxBufferBytes / 2, kMaxBufferBytes] overflowing a
        // non-empty buffer keeps the newest kMaxBufferBytes / 2 bytes from chunk.
        parser.reset();
        const std::string first(40000U, 'a');
        QVERIFY(!parser.appendChunk(first));
        std::string second(40000U, 'b');
        const std::string secondTail = "\n400;600;\n";
        second.replace(second.size() - secondTail.size(), secondTail.size(), secondTail);
        QVERIFY(parser.appendChunk(second));
        QCOMPARE(parser.pendingBytes(), SpectrumFrameParser::kMaxBufferBytes / 2U);
        QVERIFY(parser.nextFrame(0.0f));
        s = parser.smoothedSpectrum();
        QCOMPARE(s.size(), static_cast<size_t>(2));
        QCOMPARE(s[0], 0.4f);
        QCOMPARE(s[1], 0.6f);
    }

    void testZeroSteadyStateOperatorNewAllocations()
    {
        std::string frame;
        frame.reserve(512);
        for (int i = 0; i < 64; ++i) {
            frame += std::to_string((i * 15) % 1001);
            frame.push_back(';');
        }
        frame.push_back('\n');

#if !defined(PHOSPHOR_AUDIO_ASAN)
        // Positive control: confirm global operator new interposition observes
        // initial buffer growth inside libPhosphorAudio.so.
        {
            SpectrumFrameParser probe;
            ScopedAllocationCounter counter;
            probe.reserveBuffer(4096U);
            const size_t probeAllocs = counter.stop();
            QVERIFY(probeAllocs > 0U);
        }
#endif

        SpectrumFrameParser parser;
        parser.reserveBuffer(4096U);
        // Warm up first frame.
        QVERIFY(!parser.appendChunk(frame));
        QVERIFY(parser.nextFrame(0.5f));

        size_t framesParsed = 0;
        size_t steadyAllocs = 0;
        {
            ScopedAllocationCounter counter;
            for (int i = 0; i < 128; ++i) {
                (void)parser.appendChunk(frame);
                while (parser.nextFrame(0.5f)) {
                    ++framesParsed;
                }
            }
            steadyAllocs = counter.stop();
        }
        QCOMPARE(framesParsed, static_cast<size_t>(128));
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<size_t>(64));
#if !defined(PHOSPHOR_AUDIO_ASAN)
        QCOMPARE(steadyAllocs, static_cast<size_t>(0));
#else
        Q_UNUSED(steadyAllocs);
#endif
    }
};

QTEST_MAIN(TestSpectrumFrameParser)
#include "test_spectrum_frame_parser.moc"
