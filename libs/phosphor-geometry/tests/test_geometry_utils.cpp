// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorGeometry/DirectionalNeighbor.h>
#include <PhosphorGeometry/GeometryUtils.h>
#include <PhosphorGeometry/JsonKeys.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QTest>
#include <QVector>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <limits>
#include <new>
#include <span>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define PHOSPHOR_GEOMETRY_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PHOSPHOR_GEOMETRY_ASAN 1
#endif
#endif

namespace {

std::atomic<bool> g_countAllocations{false};
std::atomic<size_t> g_allocationCount{0};

} // namespace

#if !defined(PHOSPHOR_GEOMETRY_ASAN)
// Tracks global operator new allocations (both default and over-aligned, which
// libstdc++'s std::pmr::new_delete_resource() uses) across this test binary
// and libPhosphorGeometry.so. Calls std::abort() on allocation failure because
// this repository builds with -fno-exceptions.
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

__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size, std::align_val_t alignment)
{
    if (g_countAllocations.load(std::memory_order_relaxed)) {
        g_allocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    const std::size_t align = std::max(static_cast<std::size_t>(alignment), sizeof(void*));
    void* p = nullptr;
    if (posix_memalign(&p, align, size == 0 ? 1 : size) == 0 && p != nullptr) {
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

using namespace PhosphorGeometry;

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

QString referenceRectToJson(const QRect& rect)
{
    QJsonObject obj;
    obj[JsonKeys::X] = rect.x();
    obj[JsonKeys::Y] = rect.y();
    obj[JsonKeys::Width] = rect.width();
    obj[JsonKeys::Height] = rect.height();
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

} // namespace

class TestGeometryUtils : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testRectToJsonMatchesQJsonDocument()
    {
        const std::array<QRect, 6> cases = {
            QRect(0, 0, 0, 0),
            QRect(10, 20, 1920, 1080),
            QRect(-1920, -540, 3840, 2160),
            QRect(-1, -1, 1, 1),
            QRect(0, 0, std::numeric_limits<int>::max(), 1),
            QRect(std::numeric_limits<int>::min() + 1, std::numeric_limits<int>::min() + 1, 1, 1),
        };
        for (const QRect& r : cases) {
            QCOMPARE(rectToJson(r), referenceRectToJson(r));
        }
    }

    void testBasicUtilities()
    {
        const QRectF rel =
            availableAreaToOverlayCoordinates(QRectF(100.0, 50.0, 800.0, 600.0), QRect(100, 0, 1920, 1080));
        QCOMPARE(rel, QRectF(0.0, 50.0, 800.0, 600.0));

        QCOMPARE(snapToRect(QRectF(10.4, 20.6, 100.4, 50.2)), QRect(10, 21, 101, 50));
        QCOMPARE(insetRect(QRect(0, 0, 100, 80), 4), QRect(4, 4, 92, 72));
        QCOMPARE(insetRect(QRect(0, 0, 6, 6), 5), QRect(5, 5, 1, 1));
        QCOMPARE(insetRect(QRect(0, 0, 100, 80), 0), QRect(0, 0, 100, 80));
    }

    void testEnforceMinSizesGridAndSpill()
    {
        // 2x2 grid where top-left needs wider width and bottom-right needs taller height.
        QVector<QRect> zones = {
            QRect(0, 0, 400, 300),
            QRect(408, 0, 400, 300),
            QRect(0, 308, 400, 300),
            QRect(408, 308, 400, 300),
        };
        const QVector<QSize> mins = {
            QSize(520, 100),
            QSize(100, 100),
            QSize(100, 100),
            QSize(100, 420),
        };
        enforceMinSizes(zones, mins, 16, 8);
        QVERIFY(zones[0].width() >= 520);
        QVERIFY(zones[3].height() >= 420);
        // Preserves outer bounds and has no overlaps.
        QCOMPARE(zones[0].left(), 0);
        QCOMPARE(zones[1].left() + zones[1].width(), 808);
        QCOMPARE(zones[0].top(), 0);
        QCOMPARE(zones[3].top() + zones[3].height(), 608);
        QVERIFY(zones[0].right() < zones[1].left());
        QVERIFY(zones[0].bottom() < zones[2].top());

        // Exercise the 4 KiB std::pmr::monotonic_buffer_resource heap spill path
        // (512 zones -> boundaries.reserve(1024) consumes 4096 B so zoneColumn spills).
        std::vector<QRect> manyZones;
        std::vector<QSize> manyMins;
        manyZones.reserve(512);
        manyMins.reserve(512);
        for (int r = 0; r < 16; ++r) {
            for (int c = 0; c < 32; ++c) {
                manyZones.emplace_back(c * 104, r * 104, 100, 100);
                manyMins.emplace_back(60, 60);
            }
        }
        manyMins[0] = QSize(140, 140);
        enforceMinSizes(std::span<QRect>(manyZones), std::span<const QSize>(manyMins), 12, 4);
        QVERIFY(manyZones[0].width() >= 140);
        QVERIFY(manyZones[0].height() >= 140);
        QVERIFY(!manyZones[0].intersects(manyZones[1]));
        QVERIFY(!manyZones[0].intersects(manyZones[32]));
    }

    void testEnforceMinSizesPairwiseFallbackAndClamp()
    {
        // Staggered non-grid layout: vertical solveAxisBoundaries() fails because
        // zones[0] spans both rows, forcing pairwiseFallback() to steal height
        // from zones[2] for zones[1].
        std::array<QRect, 3> zones = {
            QRect(0, 0, 300, 600),
            QRect(308, 0, 500, 296),
            QRect(308, 304, 500, 296),
        };
        const std::array<QSize, 3> mins = {
            QSize(420, 100),
            QSize(100, 400),
            QSize(100, 100),
        };
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 8);
        QVERIFY(zones[0].width() >= 420);
        QVERIFY(zones[1].height() >= 400);
        QVERIFY(zones[0].right() < zones[1].left());
        QVERIFY(zones[0].right() < zones[2].left());
        QVERIFY(zones[1].bottom() < zones[2].top());

        // Horizontal pairwiseFallback: full-width top zone prevents grid solve
        // on the horizontal axis, so zones[1] steals width from zones[2].
        std::array<QRect, 3> horizFallback = {
            QRect(0, 0, 808, 300),
            QRect(0, 308, 300, 300),
            QRect(308, 308, 500, 300),
        };
        const std::array<QSize, 3> horizMins = {
            QSize(100, 100),
            QSize(450, 100),
            QSize(100, 100),
        };
        enforceMinSizes(std::span<QRect>(horizFallback), std::span<const QSize>(horizMins), 16, 8);
        QVERIFY(horizFallback[1].width() >= 450);
        QVERIFY(horizFallback[1].right() < horizFallback[2].left());

        // Clamp off-screen zones via std::span overload.
        std::array<QRect, 2> offscreen = {QRect(-50, -30, 400, 300), QRect(1800, 900, 400, 300)};
        clampZonesToScreen(std::span<QRect>(offscreen), std::span<const QSize>{}, QRect(0, 0, 1920, 1080));
        QCOMPARE(offscreen[0], QRect(0, 0, 400, 300));
        QCOMPARE(offscreen[1], QRect(1520, 780, 400, 300));
    }

    void testRemoveRectOverlapsOverloads()
    {
        QVector<QRect> overlapping = {QRect(0, 0, 600, 500), QRect(400, 0, 600, 500)};
        removeRectOverlaps(overlapping);
        QVERIFY(overlapping[0].right() < overlapping[1].left());

        QVector<QRect> overlappingGap = {QRect(0, 0, 600, 500), QRect(400, 0, 600, 500)};
        removeRectOverlaps(overlappingGap, {}, 8);
        QVERIFY(overlappingGap[1].left() - (overlappingGap[0].left() + overlappingGap[0].width()) >= 8);

        std::array<QRect, 2> spanOverlapping = {QRect(0, 0, 500, 600), QRect(0, 400, 500, 600)};
        removeRectOverlaps(std::span<QRect>(spanOverlapping));
        QVERIFY(!spanOverlapping[0].intersects(spanOverlapping[1]));
    }

    void testDirectionalNeighborSpanAndNanHandling()
    {
        const std::array<QRectF, 4> grid = {
            QRectF(0, 0, 960, 540),
            QRectF(960, 0, 960, 540),
            QRectF(0, 540, 960, 540),
            QRectF(960, 540, 960, 540),
        };
        QCOMPARE(directionalNeighbor(grid[0], std::span<const QRectF>(grid), Direction::Right), 1);
        QCOMPARE(directionalNeighbor(grid[0], std::span<const QRectF>(grid), Direction::Down), 2);
        QCOMPARE(directionalNeighbor(grid[3], std::span<const QRectF>(grid), Direction::Left), 2);
        QCOMPARE(directionalNeighbor(grid[3], std::span<const QRectF>(grid), Direction::Up), 1);

        QCOMPARE(edgeMostRect(std::span<const QRectF>(grid), Direction::Left), 0);
        QCOMPARE(edgeMostRect(std::span<const QRectF>(grid), Direction::Right), 1);
        QCOMPARE(edgeMostRect(std::span<const QRectF>(grid), Direction::Up), 0);
        QCOMPARE(edgeMostRect(std::span<const QRectF>(grid), Direction::Down), 2);

        // Braced initializer list still resolves unambiguously to const QList<QRectF>&.
        QCOMPARE(directionalNeighbor(grid[0], {grid[2], grid[1]}, Direction::Right), 1);
        QCOMPARE(edgeMostRect({grid[1], grid[0]}, Direction::Left), 1);

        // Both-axis and single-axis NaN candidates, NaN focus, and NaN in
        // edgeMostRect() are rejected rather than selected.
        const qreal nan = std::numeric_limits<qreal>::quiet_NaN();
        const std::array<QRectF, 4> withNan = {
            QRectF(nan, nan, 100, 100),
            QRectF(960, nan, 960, 540), // finite X, NaN Y
            QRectF(960, 0, 960, nan), // finite X, NaN height
            grid[1],
        };
        QCOMPARE(directionalNeighbor(grid[0], std::span<const QRectF>(withNan), Direction::Right, false), 3);
        QCOMPARE(directionalNeighbor(grid[0], std::span<const QRectF>(withNan), Direction::Right, true), 3);

        const std::array<QRectF, 3> vertNan = {
            QRectF(nan, 540, 960, 540), // NaN X, finite Y
            QRectF(0, 540, nan, 540), // NaN width, finite Y
            grid[2],
        };
        QCOMPARE(directionalNeighbor(grid[0], std::span<const QRectF>(vertNan), Direction::Down, false), 2);
        QCOMPARE(directionalNeighbor(grid[0], std::span<const QRectF>(vertNan), Direction::Down, true), 2);

        QCOMPARE(directionalNeighbor(QRectF(0, nan, 100, 100), std::span<const QRectF>(grid), Direction::Right), -1);
        QCOMPARE(edgeMostRect(std::span<const QRectF>(withNan), Direction::Right), 3);
        QCOMPARE(edgeMostRect(std::span<const QRectF>(vertNan), Direction::Down), 2);
    }

    void testZeroHeapAllocationsOnHotPaths()
    {
#if !defined(PHOSPHOR_GEOMETRY_ASAN)
        // Positive control: confirm global operator new interposition observes
        // arena spill allocations originating inside libPhosphorGeometry.so
        // when zone count exceeds the 4 KiB stack arena.
        {
            std::vector<QRect> spillZones;
            std::vector<QSize> spillMins;
            spillZones.reserve(512);
            spillMins.reserve(512);
            for (int r = 0; r < 16; ++r) {
                for (int c = 0; c < 32; ++c) {
                    spillZones.emplace_back(c * 104, r * 104, 100, 100);
                    spillMins.emplace_back(60, 60);
                }
            }
            spillMins[0] = QSize(140, 140);
            ScopedAllocationCounter probe;
            enforceMinSizes(std::span<QRect>(spillZones), std::span<const QSize>(spillMins), 12, 4);
            const size_t probeAllocs = probe.stop();
            QVERIFY(probeAllocs > 0U);
        }
#endif

        std::array<QRect, 16> gridBase{};
        std::array<QSize, 16> gridMins{};
        std::array<QRectF, 16> rectsF{};
        for (size_t i = 0; i < 16; ++i) {
            const int c = static_cast<int>(i % 4);
            const int r = static_cast<int>(i / 4);
            gridBase[i] = QRect(c * 478, r * 268, 470, 260);
            gridMins[i] = QSize(120, 120);
            rectsF[i] = QRectF(gridBase[i]);
        }
        gridMins[1] = QSize(620, 120);
        gridMins[5] = QSize(120, 360);

        std::array<QRect, 64> grid64Base{};
        std::array<QSize, 64> grid64Mins{};
        for (size_t i = 0; i < 64; ++i) {
            const int c = static_cast<int>(i % 8);
            const int r = static_cast<int>(i / 8);
            grid64Base[i] = QRect(c * 234, r * 134, 230, 130);
            grid64Mins[i] = QSize(120, 120);
        }
        grid64Mins[3] = QSize(340, 120);
        grid64Mins[19] = QSize(120, 200);

        // Worst-case 64 zones with 128 distinct X boundaries (64x1 strip).
        std::array<QRect, 64> strip64Base{};
        std::array<QSize, 64> strip64Mins{};
        for (size_t i = 0; i < 64; ++i) {
            strip64Base[i] = QRect(static_cast<int>(i) * 104, 0, 100, 400);
            strip64Mins[i] = QSize(60, 60);
        }
        strip64Mins[0] = QSize(180, 60);

        std::array<QRect, 16> work{};
        std::array<QRect, 64> work64{};
        std::array<QRect, 64> workStrip64{};
        int navSum = 0;
        size_t allocs = 0;
        {
            ScopedAllocationCounter counter;
            for (int iter = 0; iter < 16; ++iter) {
                work = gridBase;
                enforceMinSizes(std::span<QRect>(work), std::span<const QSize>(gridMins), 16, 8);
                clampZonesToScreen(std::span<QRect>(work), std::span<const QSize>(gridMins), QRect(0, 0, 1920, 1080));
                removeRectOverlaps(std::span<QRect>(work), std::span<const QSize>(gridMins), 8);
                work64 = grid64Base;
                enforceMinSizes(std::span<QRect>(work64), std::span<const QSize>(grid64Mins), 12, 4);
                workStrip64 = strip64Base;
                enforceMinSizes(std::span<QRect>(workStrip64), std::span<const QSize>(strip64Mins), 12, 4);
                navSum += directionalNeighbor(rectsF[5], std::span<const QRectF>(rectsF), Direction::Right);
                navSum += edgeMostRect(std::span<const QRectF>(rectsF), Direction::Down);
            }
            allocs = counter.stop();
        }
        QVERIFY(navSum > 0);
        QVERIFY(work[1].width() >= 620);
        QVERIFY(work[5].height() >= 360);
        QVERIFY(work64[3].width() >= 340);
        QVERIFY(work64[19].height() >= 200);
        QVERIFY(workStrip64[0].width() >= 180);
#if !defined(PHOSPHOR_GEOMETRY_ASAN)
        QCOMPARE(allocs, static_cast<size_t>(0));
#else
        Q_UNUSED(allocs);
#endif
    }
};

QTEST_GUILESS_MAIN(TestGeometryUtils)
#include "test_geometry_utils.moc"
