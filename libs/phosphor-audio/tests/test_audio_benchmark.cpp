// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/SpectrumFrameParser.h>

#include <QTest>

#include <cstddef>
#include <string>

using PhosphorAudio::SpectrumFrameParser;

namespace {

std::string makeFrame(int barCount, int seed)
{
    std::string line;
    line.reserve(static_cast<std::size_t>(barCount) * 5U + 2U);
    for (int i = 0; i < barCount; ++i) {
        const int val = ((i * 73 + seed * 31) % 1001);
        line += std::to_string(val);
        line.push_back(';');
    }
    line.push_back('\n');
    return line;
}

} // namespace

class TestAudioBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void benchmarkParseAndSmooth_64Bars()
    {
        const std::string frame = makeFrame(64, 7);
        SpectrumFrameParser parser;
        parser.reserveBuffer(4096U);
        (void)parser.appendChunk(frame);
        QVERIFY(parser.nextFrame(0.5f));
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<std::size_t>(64));

        double sink = 0.0;
        QBENCHMARK {
            (void)parser.appendChunk(frame);
            while (parser.nextFrame(0.5f)) {
                const auto s = parser.smoothedSpectrum();
                sink += static_cast<double>(s[0] + s[63]);
            }
        }
        QVERIFY(sink > 0.0);
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<std::size_t>(64));
    }

    void benchmarkParseAndSmooth_256Bars()
    {
        const std::string frame = makeFrame(256, 13);
        SpectrumFrameParser parser;
        parser.reserveBuffer(4096U);
        (void)parser.appendChunk(frame);
        QVERIFY(parser.nextFrame(0.5f));
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<std::size_t>(256));

        double sink = 0.0;
        QBENCHMARK {
            (void)parser.appendChunk(frame);
            while (parser.nextFrame(0.5f)) {
                const auto s = parser.smoothedSpectrum();
                sink += static_cast<double>(s[0] + s[255]);
            }
        }
        QVERIFY(sink > 0.0);
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<std::size_t>(256));
    }

    void benchmarkStreamBurst_16Frames_64Bars()
    {
        std::string burst;
        for (int f = 0; f < 16; ++f) {
            burst += makeFrame(64, f);
        }
        SpectrumFrameParser parser;
        parser.reserveBuffer(8192U);
        (void)parser.appendChunk(burst);
        while (parser.nextFrame(0.5f)) { }
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<std::size_t>(64));

        double sink = 0.0;
        QBENCHMARK {
            (void)parser.appendChunk(burst);
            while (parser.nextFrame(0.5f)) {
                const auto s = parser.smoothedSpectrum();
                sink += static_cast<double>(s[0] + s[63]);
            }
        }
        QVERIFY(sink > 0.0);
        QCOMPARE(parser.smoothedSpectrum().size(), static_cast<std::size_t>(64));
    }
};

QTEST_MAIN(TestAudioBenchmark)
#include "test_audio_benchmark.moc"
