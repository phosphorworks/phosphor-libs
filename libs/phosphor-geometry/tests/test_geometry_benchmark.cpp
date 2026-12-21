// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorGeometry/DirectionalNeighbor.h>
#include <PhosphorGeometry/GeometryUtils.h>

#include <QList>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QTest>
#include <QVector>

#include <algorithm>
#include <cstdint>

using namespace PhosphorGeometry;

namespace {

QVector<QRect> makeGridZones(int cols, int rows, int cellW, int cellH, int gap)
{
    QVector<QRect> zones;
    zones.reserve(cols * rows);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            zones.append(QRect(c * (cellW + gap), r * (cellH + gap), cellW, cellH));
        }
    }
    return zones;
}

QVector<QSize> makeMinSizes(int count, int wideIndex, int wideMinW, int tallIndex, int tallMinH)
{
    QVector<QSize> mins(count, QSize(120, 120));
    if (wideIndex < count) {
        mins[wideIndex].setWidth(wideMinW);
    }
    if (tallIndex < count) {
        mins[tallIndex].setHeight(tallMinH);
    }
    return mins;
}

QList<QRectF> makeGridRectsF(int cols, int rows, qreal cellW, qreal cellH, qreal gap)
{
    QList<QRectF> rects;
    rects.reserve(cols * rows);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            rects.append(QRectF(c * (cellW + gap), r * (cellH + gap), cellW, cellH));
        }
    }
    return rects;
}

} // namespace

class TestGeometryBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void benchmarkEnforceMinSizes_16Zones_Grid()
    {
        const QVector<QRect> base = makeGridZones(4, 4, 470, 260, 8);
        const QVector<QSize> mins = makeMinSizes(16, 1, 620, 5, 360);
        QVector<QRect> scratch(base.size());

        uint64_t sink = 0;
        QBENCHMARK {
            std::copy(base.cbegin(), base.cend(), scratch.begin());
            enforceMinSizes(scratch, mins, 16, 8);
            sink += static_cast<uint64_t>(scratch[1].width() + scratch[5].height());
        }
        QVERIFY(sink > 0U);
        QVERIFY(scratch[1].width() >= 620);
        QVERIFY(scratch[5].height() >= 360);
    }

    void benchmarkEnforceMinSizes_64Zones_Grid()
    {
        const QVector<QRect> base = makeGridZones(8, 8, 230, 130, 4);
        const QVector<QSize> mins = makeMinSizes(64, 3, 340, 19, 200);
        QVector<QRect> scratch(base.size());

        uint64_t sink = 0;
        QBENCHMARK {
            std::copy(base.cbegin(), base.cend(), scratch.begin());
            enforceMinSizes(scratch, mins, 12, 4);
            sink += static_cast<uint64_t>(scratch[3].width() + scratch[19].height());
        }
        QVERIFY(sink > 0U);
        QVERIFY(scratch[3].width() >= 340);
        QVERIFY(scratch[19].height() >= 200);
    }

    void benchmarkEnforceMinSizes_16Zones_NoAdjustment()
    {
        const QVector<QRect> base = makeGridZones(4, 4, 470, 260, 8);
        const QVector<QSize> mins(16, QSize(120, 120));
        QVector<QRect> scratch(base.size());

        uint64_t sink = 0;
        QBENCHMARK {
            std::copy(base.cbegin(), base.cend(), scratch.begin());
            enforceMinSizes(scratch, mins, 16, 8);
            sink += static_cast<uint64_t>(scratch[0].width());
        }
        QVERIFY(sink > 0U);
        QCOMPARE(scratch, base);
    }

    // A stack of 200 zones beside a main zone, every one at its minimum but the two donors at
    // the ends, with one short zone in the middle. The room passes along a relay chain of about
    // 100 zones on each side.
    void benchmarkEnforceMinSizes_200ZoneStack_RelayChain()
    {
        constexpr int stack = 200;
        QVector<QRect> base(stack + 1);
        QVector<QSize> mins(stack + 1);
        int top = 0;
        for (int k = 1; k <= stack; ++k) {
            const bool donor = k == 1 || k == stack;
            const int height = donor ? 120 : 60;
            base[k] = QRect(1000, top, 500, height);
            mins[k] = QSize(0, k == stack / 2 ? 120 : 60);
            top += height;
        }
        base[0] = QRect(0, 0, 1000, top);
        QVector<QRect> scratch(base.size());

        uint64_t sink = 0;
        QBENCHMARK {
            std::copy(base.cbegin(), base.cend(), scratch.begin());
            enforceMinSizes(scratch, mins, 16, 0);
            sink += static_cast<uint64_t>(scratch[stack / 2].height());
        }
        QVERIFY(sink > 0U);
        QCOMPARE(scratch[stack / 2].height(), 120);
    }

    // One long edge with 100 zones above it and 100 zones below it, shifted by half a zone, so
    // a steal moves all 200 zones together. A zone beside them spans both rows, so the axis
    // solver gives up and the pairwise fallback runs. The zones are listed in reverse order.
    void benchmarkEnforceMinSizes_200ZoneStaggeredEdge()
    {
        constexpr int perRow = 100;
        constexpr int width = 100;
        QVector<QRect> base;
        QVector<QSize> mins;
        base.append(QRect(0, 0, 200, 200));
        mins.append(QSize(0, 0));
        for (int k = perRow - 1; k >= 0; --k) {
            base.append(QRect(200 + k * width + width / 2, 100, width, 100));
            mins.append(QSize(0, 0));
            base.append(QRect(200 + k * width, 0, width, 100));
            mins.append(QSize(0, k == perRow / 2 ? 150 : 0));
        }
        const qsizetype shortIndex = mins.indexOf(QSize(0, 150));
        QVector<QRect> scratch(base.size());

        uint64_t sink = 0;
        QBENCHMARK {
            std::copy(base.cbegin(), base.cend(), scratch.begin());
            enforceMinSizes(scratch, mins, 16, 0);
            sink += static_cast<uint64_t>(scratch[shortIndex].height());
        }
        QVERIFY(sink > 0U);
        QCOMPARE(scratch[shortIndex].height(), 150);
        for (qsizetype k = 1; k < scratch.size(); ++k) {
            QVERIFY(scratch[k].height() >= GeometryDefaults::MinRectSizePx);
        }
    }

    void benchmarkRectToJson_100Rects()
    {
        const QVector<QRect> rects = makeGridZones(10, 10, 190, 100, 4);
        uint64_t sink = 0;
        QBENCHMARK {
            for (const QRect& r : rects) {
                sink += static_cast<uint64_t>(rectToJson(r).size());
            }
        }
        QVERIFY(sink > 0U);
    }

    void benchmarkDirectionalNeighbor_64Zones()
    {
        const QList<QRectF> rects = makeGridRectsF(8, 8, 230.0, 130.0, 4.0);
        const QRectF focus = rects[27];

        uint64_t sink = 0;
        QBENCHMARK {
            sink += static_cast<uint64_t>(directionalNeighbor(focus, rects, Direction::Left) + 1);
            sink += static_cast<uint64_t>(directionalNeighbor(focus, rects, Direction::Right) + 1);
            sink += static_cast<uint64_t>(directionalNeighbor(focus, rects, Direction::Up) + 1);
            sink += static_cast<uint64_t>(directionalNeighbor(focus, rects, Direction::Down) + 1);
        }
        QVERIFY(sink > 0U);
    }

    void benchmarkEdgeMostRect_64Zones()
    {
        const QList<QRectF> rects = makeGridRectsF(8, 8, 230.0, 130.0, 4.0);

        uint64_t sink = 0;
        QBENCHMARK {
            sink += static_cast<uint64_t>(edgeMostRect(rects, Direction::Left) + 1);
            sink += static_cast<uint64_t>(edgeMostRect(rects, Direction::Right) + 1);
            sink += static_cast<uint64_t>(edgeMostRect(rects, Direction::Up) + 1);
            sink += static_cast<uint64_t>(edgeMostRect(rects, Direction::Down) + 1);
        }
        QVERIFY(sink > 0U);
    }
};

QTEST_GUILESS_MAIN(TestGeometryBenchmark)
#include "test_geometry_benchmark.moc"
