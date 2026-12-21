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

    /// A zone short of its minimum takes room from a zone past its direct
    /// neighbor when the neighbor sits at its own minimum: the neighbor takes
    /// the room from the next zone on the same side and passes it on. A main
    /// zone that spans every row keeps the axis solver out, so the pairwise
    /// fallback handles the stack.
    void testEnforceMinSizesPairwiseFallbackPassesRoomAlongAStack()
    {
        std::array<QRect, 4> sidebar = {
            QRect(0, 0, 1400, 1200),
            QRect(1400, 0, 600, 400),
            QRect(1400, 400, 600, 400),
            QRect(1400, 800, 600, 400),
        };
        const std::array<QSize, 4> sidebarMins = {QSize(0, 0), QSize(0, 600), QSize(0, 300), QSize(0, 0)};
        enforceMinSizes(std::span<QRect>(sidebar), std::span<const QSize>(sidebarMins), 16, 0);
        QVERIFY2(sidebar[1].height() >= 600, qPrintable(QString::number(sidebar[1].height())));
        QVERIFY2(sidebar[2].height() >= 300, qPrintable(QString::number(sidebar[2].height())));
        for (size_t i = 0; i < sidebar.size(); ++i) {
            QVERIFY(QRect(0, 0, 2000, 1200).contains(sidebar[i]));
            for (size_t j = i + 1; j < sidebar.size(); ++j) {
                QVERIFY(!sidebar[i].intersects(sidebar[j]));
            }
        }

        // The main zone that spans every row keeps its rect, and the stack
        // tiles its column with no gap.
        QCOMPARE(sidebar[0], QRect(0, 0, 1400, 1200));
        QCOMPARE(sidebar[1].top(), 0);
        QCOMPARE(sidebar[1].height() + sidebar[2].height() + sidebar[3].height(), 1200);
        QCOMPARE(sidebar[2].top(), sidebar[1].top() + sidebar[1].height());
        QCOMPARE(sidebar[3].top(), sidebar[2].top() + sidebar[2].height());

        // A short zone in the middle of the stack, with a neighbor at its
        // minimum on each side, takes the room from one side only. The zone
        // past the other neighbor keeps its height.
        std::array<QRect, 6> five = {
            QRect(0, 0, 1400, 1200),    QRect(1400, 0, 600, 240),   QRect(1400, 240, 600, 240),
            QRect(1400, 480, 600, 240), QRect(1400, 720, 600, 240), QRect(1400, 960, 600, 240),
        };
        const std::array<QSize, 6> fiveMins = {QSize(0, 0),   QSize(0, 0),   QSize(0, 240),
                                               QSize(0, 400), QSize(0, 240), QSize(0, 0)};
        enforceMinSizes(std::span<QRect>(five), std::span<const QSize>(fiveMins), 16, 0);
        QVERIFY2(five[3].height() >= 400, qPrintable(QString::number(five[3].height())));
        QCOMPARE(five[2].height(), 240);
        QCOMPARE(five[4].height(), 240);
        QVERIFY2(five[1].height() == 240 || five[5].height() == 240,
                 qPrintable(QStringLiteral("%1 %2").arg(five[1].height()).arg(five[5].height())));
        QCOMPARE(five[0], QRect(0, 0, 1400, 1200));
        int stackHeight = 0;
        for (size_t i = 1; i < five.size(); ++i) {
            stackHeight += five[i].height();
            if (i > 1) {
                QCOMPARE(five[i].top(), five[i - 1].top() + five[i - 1].height());
            }
        }
        QCOMPARE(stackHeight, 1200);

        // The same along a row, on the low side: the last zone grows to the left.
        std::array<QRect, 4> row = {
            QRect(0, 0, 2000, 800),
            QRect(0, 800, 500, 400),
            QRect(500, 800, 500, 400),
            QRect(1000, 800, 1000, 400),
        };
        const std::array<QSize, 4> rowMins = {QSize(0, 0), QSize(0, 0), QSize(400, 0), QSize(1400, 0)};
        enforceMinSizes(std::span<QRect>(row), std::span<const QSize>(rowMins), 16, 0);
        QVERIFY2(row[3].width() >= 1400, qPrintable(QString::number(row[3].width())));
        QVERIFY2(row[2].width() >= 400, qPrintable(QString::number(row[2].width())));
        QCOMPARE(row[0], QRect(0, 0, 2000, 800));
        QCOMPARE(row[1].left(), 0);
        QCOMPARE(row[1].width() + row[2].width() + row[3].width(), 2000);
        for (size_t i = 0; i < row.size(); ++i) {
            QVERIFY(QRect(0, 0, 2000, 1200).contains(row[i]));
            for (size_t j = i + 1; j < row.size(); ++j) {
                QVERIFY(!row[i].intersects(row[j]));
            }
        }
    }

    // A long stack: the room for the zone at one end comes from far along
    // the stack, one zone further each round. The fallback gives it all, in
    // both directions.
    void testEnforceMinSizesPairwiseFallbackPassesRoomAlongALongStack_data()
    {
        QTest::addColumn<bool>("shortAtBottom");
        QTest::newRow("short zone at the top") << false;
        QTest::newRow("short zone at the bottom") << true;
    }

    void testEnforceMinSizesPairwiseFallbackPassesRoomAlongALongStack()
    {
        QFETCH(bool, shortAtBottom);
        std::array<QRect, 9> zones;
        zones[0] = QRect(0, 0, 1400, 1200);
        for (int k = 0; k < 8; ++k) {
            zones[static_cast<size_t>(k) + 1] = QRect(1400, 150 * k, 600, 150);
        }
        std::array<QSize, 9> mins{};
        const size_t shortZone = shortAtBottom ? 8 : 1;
        mins[shortZone] = QSize(0, 700);
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        QVERIFY2(zones[shortZone].height() >= 700, qPrintable(QString::number(zones[shortZone].height())));
        QCOMPARE(zones[0], QRect(0, 0, 1400, 1200));
        QCOMPARE(zones[1].top(), 0);
        int stackHeight = 0;
        for (size_t i = 1; i < zones.size(); ++i) {
            QVERIFY2(zones[i].height() > 0, qPrintable(QString::number(i)));
            QCOMPARE(zones[i].left(), 1400);
            QCOMPARE(zones[i].width(), 600);
            stackHeight += zones[i].height();
            if (i > 1) {
                QCOMPARE(zones[i].top(), zones[i - 1].top() + zones[i - 1].height());
            }
        }
        QCOMPARE(stackHeight, 1200);
    }

    // A relay passes on only what the zone that asks still needs. The zone
    // between keeps its minimum, and the zone at the far end gives only that
    // need, not the room the zone between holds as well.
    void testEnforceMinSizesPairwiseFallbackRelaysOnlyTheNeed()
    {
        std::array<QRect, 6> zones = {
            QRect(0, 0, 100, 100),  QRect(100, 0, 100, 50),  QRect(100, 50, 100, 50),
            QRect(200, 0, 200, 50), QRect(200, 50, 200, 50), QRect(0, 100, 400, 50),
        };
        const std::array<QSize, 6> mins = {QSize(150, 0), QSize(100, 0), QSize(100, 0),
                                           QSize(0, 0),   QSize(0, 0),   QSize(0, 0)};
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        QCOMPARE(zones[0], QRect(0, 0, 150, 100));
        QCOMPARE(zones[1], QRect(150, 0, 100, 50));
        QCOMPARE(zones[2], QRect(150, 50, 100, 50));
        QCOMPARE(zones[3], QRect(250, 0, 150, 50));
        QCOMPARE(zones[4], QRect(250, 50, 150, 50));
        QCOMPARE(zones[5], QRect(0, 100, 400, 50));
    }

    // A zone that asks both sides, with a chain of relays on each, gets its
    // room from one side. When one chain has the room, the chain on the other
    // side takes none: each relay needs no more than the zone it relays for,
    // and the room counts wherever it is along the chain. With a shorter
    // chain below, the room comes up from below while the chain above still
    // asks, three zones away.
    void testEnforceMinSizesPairwiseFallbackTakesTheNeedFromOneSide_data()
    {
        QTest::addColumn<int>("relaysAbove");
        QTest::addColumn<int>("relaysBelow");
        QTest::newRow("two relays each side") << 2 << 2;
        QTest::newRow("four relays above, three below") << 4 << 3;
    }

    void testEnforceMinSizesPairwiseFallbackTakesTheNeedFromOneSide()
    {
        QFETCH(int, relaysAbove);
        QFETCH(int, relaysBelow);
        // The left zone, a donor, the relays, the zone that asks, the relays and a donor.
        const size_t stack = static_cast<size_t>(relaysAbove + relaysBelow) + 3;
        const int stackHeight = 600 + 150 * (relaysAbove + relaysBelow + 1);
        std::vector<QRect> zones(stack + 1);
        std::vector<QSize> mins(stack + 1);
        zones[0] = QRect(0, 0, 1400, stackHeight);
        int top = 0;
        for (size_t k = 0; k < stack; ++k) {
            const bool donor = k == 0 || k == stack - 1;
            const int height = donor ? 300 : 150;
            zones[k + 1] = QRect(1400, top, 600, height);
            top += height;
            if (!donor) {
                mins[k + 1] = QSize(0, 150);
            }
        }
        const size_t asks = static_cast<size_t>(relaysAbove) + 2;
        mins[asks] = QSize(0, 300);
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        QCOMPARE(zones[0], QRect(0, 0, 1400, stackHeight));
        QCOMPARE(zones[asks].height(), 300);
        for (size_t k = 2; k < stack; ++k) {
            if (k != asks) {
                QCOMPARE(zones[k].height(), 150);
            }
        }
        // One end gave 150 and the other gave nothing.
        QCOMPARE(std::min(zones[1].height(), zones[stack].height()), 150);
        QCOMPARE(std::max(zones[1].height(), zones[stack].height()), 300);
        QCOMPARE(zones[1].top(), 0);
        for (size_t k = 2; k <= stack; ++k) {
            QCOMPARE(zones[k].top(), zones[k - 1].bottom() + 1);
            QCOMPARE(zones[k].left(), 1400);
            QCOMPARE(zones[k].width(), 600);
        }
        QCOMPARE(zones[stack].bottom(), stackHeight - 1);
    }

    // Two short zones side by side in a stack ask each other for room, so their requests form
    // a cycle. Each one still gets its room from the relays and the donor on its own side, and
    // the room that one side holds does not count for the other.
    void testEnforceMinSizesPairwiseFallbackFeedsTwoShortNeighbors_data()
    {
        QTest::addColumn<int>("relaysAbove");
        QTest::addColumn<int>("relaysBelow");
        QTest::newRow("no relays") << 0 << 0;
        QTest::newRow("one relay each side") << 1 << 1;
        QTest::newRow("two relays above, three below") << 2 << 3;
        QTest::newRow("seven relays each side") << 7 << 7;
        QTest::newRow("eight relays above, seven below") << 8 << 7;
    }

    void testEnforceMinSizesPairwiseFallbackFeedsTwoShortNeighbors()
    {
        QFETCH(int, relaysAbove);
        QFETCH(int, relaysBelow);
        // The left zone, then a donor, the relays, two zones that ask, the relays and a donor.
        const size_t stack = static_cast<size_t>(relaysAbove + relaysBelow) + 4;
        const int stackHeight = 600 + 150 * (relaysAbove + relaysBelow + 2);
        std::vector<QRect> zones(stack + 1);
        std::vector<QSize> mins(stack + 1);
        zones[0] = QRect(0, 0, 1400, stackHeight);
        const size_t firstAsks = static_cast<size_t>(relaysAbove) + 2;
        int top = 0;
        for (size_t k = 1; k <= stack; ++k) {
            const bool donor = k == 1 || k == stack;
            const int height = donor ? 300 : 150;
            zones[k] = QRect(1400, top, 600, height);
            top += height;
            mins[k] = QSize(0, (k == firstAsks || k == firstAsks + 1) ? 300 : 150);
        }
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        QCOMPARE(zones[0], QRect(0, 0, 1400, stackHeight));
        // The two donors hold just the room that the two zones need, so every zone ends at its
        // minimum.
        int expectedTop = 0;
        for (size_t k = 1; k <= stack; ++k) {
            const int expectedHeight = mins[k].height();
            QCOMPARE(zones[k], QRect(1400, expectedTop, 600, expectedHeight));
            expectedTop += expectedHeight;
        }
        QCOMPARE(expectedTop, stackHeight);
    }

    // A row of columns: a donor, relays, a short zone S, a relay A, and a
    // column split into B1 over B2. B1 has some room, less than S needs, and
    // B2 has none, so A asks both of them to relay. A steal
    // across the edge of A moves B1 and B2 together, so the side of A holds
    // no room, and S takes its room from the donor on the other side. A bar
    // across the top keeps the columns out of the boundary solver.
    void testEnforceMinSizesPairwiseFallbackCountsAnEdgeOnce_data()
    {
        QTest::addColumn<int>("leftRelays");
        QTest::newRow("two relays") << 2;
        QTest::newRow("eight relays") << 8;
    }

    void testEnforceMinSizesPairwiseFallbackCountsAnEdgeOnce()
    {
        QFETCH(int, leftRelays);
        const auto relays = static_cast<size_t>(leftRelays);
        // The bar, the donor, the relays, S, A, B1 and B2.
        const size_t count = relays + 6;
        const int totalWidth = 300 + 200 * leftRelays + 200 + 200 + 400;
        std::vector<QRect> zones(count);
        std::vector<QSize> mins(count);
        zones[0] = QRect(0, 0, totalWidth, 100);
        zones[1] = QRect(0, 100, 300, 1000);
        mins[1] = QSize(100, 0);
        int left = 300;
        for (size_t k = 0; k < relays; ++k) {
            zones[2 + k] = QRect(left, 100, 200, 1000);
            mins[2 + k] = QSize(200, 0);
            left += 200;
        }
        const size_t shortZone = relays + 2;
        zones[shortZone] = QRect(left, 100, 200, 1000);
        mins[shortZone] = QSize(400, 0);
        zones[shortZone + 1] = QRect(left + 200, 100, 200, 1000);
        mins[shortZone + 1] = QSize(200, 0);
        zones[shortZone + 2] = QRect(left + 400, 100, 400, 500);
        mins[shortZone + 2] = QSize(250, 0);
        zones[shortZone + 3] = QRect(left + 400, 600, 400, 500);
        mins[shortZone + 3] = QSize(400, 0);
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);

        QCOMPARE(zones[0], QRect(0, 0, totalWidth, 100));
        QCOMPARE(zones[1], QRect(0, 100, 100, 1000));
        int expectedLeft = 100;
        for (size_t k = 0; k < relays; ++k) {
            QCOMPARE(zones[2 + k], QRect(expectedLeft, 100, 200, 1000));
            expectedLeft += 200;
        }
        QCOMPARE(zones[shortZone], QRect(expectedLeft, 100, 400, 1000));
        QCOMPARE(zones[shortZone + 1], QRect(expectedLeft + 400, 100, 200, 1000));
        QCOMPARE(zones[shortZone + 2], QRect(expectedLeft + 600, 100, 400, 500));
        QCOMPARE(zones[shortZone + 3], QRect(expectedLeft + 600, 600, 400, 500));
    }

    // S sits above L, and C1 sits above C2 across their right edge. C1 has
    // room for S, but a steal from C1 moves C2 too, because C2 is across the
    // edge from L, which moves with S. C2 sits at its minimum, so it caps the
    // steal. C2 must take the room from D first. A bar across the top keeps
    // the columns out of the boundary solver. In the second row L is short
    // too, so C2 relays for two zones that move together.
    void testEnforceMinSizesPairwiseFallbackAsksTheZoneThatLimitsTheSteal_data()
    {
        QTest::addColumn<bool>("lowerShort");
        QTest::newRow("upper zone short") << false;
        QTest::newRow("both zones short") << true;
    }

    void testEnforceMinSizesPairwiseFallbackAsksTheZoneThatLimitsTheSteal()
    {
        QFETCH(bool, lowerShort);
        std::array<QRect, 6> zones = {
            QRect(0, 0, 1200, 100),    QRect(0, 100, 400, 500),   QRect(0, 600, 400, 500),
            QRect(400, 100, 400, 700), QRect(400, 800, 400, 300), QRect(800, 100, 400, 1000),
        };
        const std::array<QSize, 6> mins = {QSize(0, 0), QSize(600, 0), QSize(lowerShort ? 600 : 0, 0),
                                           QSize(0, 0), QSize(400, 0), QSize(0, 0)};
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        QCOMPARE(zones[0], QRect(0, 0, 1200, 100));
        QCOMPARE(zones[1], QRect(0, 100, 600, 500));
        QCOMPARE(zones[2], QRect(0, 600, 600, 500));
        QCOMPARE(zones[3], QRect(600, 100, 400, 700));
        QCOMPARE(zones[4], QRect(600, 800, 400, 300));
        QCOMPARE(zones[5], QRect(1000, 100, 200, 1000));
    }

    // Four columns under a bar, and the minimums fit with no pixel to spare.
    // The short zone at the top left needs 300. Its neighbor can give 120,
    // and the zone below that neighbor caps the steal at 20. That zone must
    // ask for the whole rest of the short zone, 280, and not only for the 100
    // that the neighbor can pass on. Else the chain behind it stops short.
    void testEnforceMinSizesPairwiseFallbackAsksForTheWholeRest()
    {
        std::array<QRect, 8> zones = {
            QRect(0, 0, 1200, 100),   QRect(0, 100, 80, 450),    QRect(0, 550, 80, 550),    QRect(80, 100, 170, 600),
            QRect(80, 700, 170, 400), QRect(250, 100, 600, 700), QRect(250, 800, 600, 300), QRect(850, 100, 350, 1000),
        };
        const std::array<QSize, 8> mins = {
            QSize(0, 0),   QSize(380, 0), QSize(0, 0),   QSize(0, 0),
            QSize(150, 0), QSize(341, 0), QSize(540, 0), QSize(130, 0),
        };
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        const std::array<QRect, 8> expected = {
            QRect(0, 0, 1200, 100),    QRect(0, 100, 380, 450),     QRect(0, 550, 380, 550),
            QRect(380, 100, 150, 600), QRect(380, 700, 150, 400),   QRect(530, 100, 540, 700),
            QRect(530, 800, 540, 300), QRect(1070, 100, 130, 1000),
        };
        for (size_t k = 0; k < zones.size(); ++k) {
            QCOMPARE(zones[k], expected[k]);
        }
    }

    // Four columns under a bar, and the minimums fit with 7 px to spare. The
    // short zone at the bottom of the third column takes room from the zone
    // on its left. The top zone of that column sits at its minimum and caps
    // the steal, so the short zone asks it to take room from the first
    // column. The top zone of the third column relays for the last column. It
    // asks the same zone for more room, but its own room already covers its
    // request, so the request of the short zone must win.
    void testEnforceMinSizesPairwiseFallbackServesAShortZoneBeforeARelay()
    {
        std::array<QRect, 11> zones = {
            QRect(0, 0, 1200, 100),     QRect(0, 100, 360, 300),   QRect(0, 400, 360, 700),   QRect(360, 100, 460, 300),
            QRect(360, 400, 460, 200),  QRect(360, 600, 460, 500), QRect(820, 100, 310, 150), QRect(820, 250, 310, 750),
            QRect(820, 1000, 310, 100), QRect(1130, 100, 70, 250), QRect(1130, 350, 70, 750),
        };
        const std::array<QSize, 11> mins = {
            QSize(0, 0),   QSize(151, 0), QSize(190, 0), QSize(520, 0), QSize(0, 0),   QSize(520, 0),
            QSize(271, 0), QSize(0, 0),   QSize(330, 0), QSize(78, 0),  QSize(153, 0),
        };
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        const std::array<QRect, 11> expected = {
            QRect(0, 0, 1200, 100),     QRect(0, 100, 197, 300),    QRect(0, 400, 197, 700),
            QRect(197, 100, 520, 300),  QRect(197, 400, 520, 200),  QRect(197, 600, 520, 500),
            QRect(717, 100, 330, 150),  QRect(717, 250, 330, 750),  QRect(717, 1000, 330, 100),
            QRect(1047, 100, 153, 250), QRect(1047, 350, 153, 750),
        };
        for (size_t k = 0; k < zones.size(); ++k) {
            QCOMPARE(zones[k], expected[k]);
        }
    }

    // With an inner gap, the zones across an edge do not touch. The fallback
    // finds them across the gap, moves the edge in each of them, and keeps
    // each gap as it was: a gap one pixel off the inner gap too.
    void testEnforceMinSizesPairwiseFallbackKeepsTheInnerGap_data()
    {
        QTest::addColumn<int>("lowerLeft");
        QTest::newRow("same gap") << 108;
        QTest::newRow("gap one pixel off") << 107;
    }

    void testEnforceMinSizesPairwiseFallbackKeepsTheInnerGap()
    {
        QFETCH(int, lowerLeft);
        std::array<QRect, 3> zones = {
            QRect(0, 0, 100, 100),
            QRect(108, 0, 192, 50),
            QRect(lowerLeft, 50, 300 - lowerLeft, 50),
        };
        const std::array<int, 3> gaps = {0, zones[1].left() - (zones[0].right() + 1),
                                         zones[2].left() - (zones[0].right() + 1)};
        const std::array<QSize, 3> mins = {QSize(200, 0), QSize(0, 0), QSize(0, 0)};
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 13, 8);
        QVERIFY2(zones[0].width() >= 200, qPrintable(QString::number(zones[0].width())));
        for (size_t i = 1; i < zones.size(); ++i) {
            QCOMPARE(zones[i].left() - (zones[0].right() + 1), gaps[i]);
            QCOMPARE(zones[i].right(), 299);
            QVERIFY(!zones[0].intersects(zones[i]));
        }
        QVERIFY(!zones[1].intersects(zones[2]));
        QCOMPARE(zones[0], QRect(0, 0, zones[0].width(), 100));
    }

    // Two stack columns whose rows line up, beside a main zone. The middle
    // zone of the first column is short. It takes room from the zone below
    // it, and the second column keeps its rows: a row there that only lines
    // up with the moved edge would go below its own minimum.
    void testEnforceMinSizesPairwiseFallbackKeepsAlignedColumnsApart()
    {
        std::array<QRect, 7> zones = {
            QRect(0, 0, 1000, 1200),    QRect(1000, 0, 500, 400), QRect(1000, 400, 500, 400),
            QRect(1000, 800, 500, 400), QRect(1500, 0, 500, 400), QRect(1500, 400, 500, 400),
            QRect(1500, 800, 500, 400),
        };
        const std::array<QSize, 7> mins = {QSize(0, 0),   QSize(0, 400), QSize(0, 600), QSize(0, 0),
                                           QSize(0, 400), QSize(0, 0),   QSize(0, 400)};
        enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(mins), 16, 0);
        QVERIFY2(zones[2].height() >= 600, qPrintable(QString::number(zones[2].height())));
        QCOMPARE(zones[1], QRect(1000, 0, 500, 400));
        QCOMPARE(zones[3].top(), zones[2].top() + zones[2].height());
        QCOMPARE(zones[3].top() + zones[3].height(), 1200);
        QCOMPARE(zones[0], QRect(0, 0, 1000, 1200));
        QCOMPARE(zones[4], QRect(1500, 0, 500, 400));
        QCOMPARE(zones[5], QRect(1500, 400, 500, 400));
        QCOMPARE(zones[6], QRect(1500, 800, 500, 400));
    }

    // Two rows split at different places, beside a main zone that spans the
    // screen. The top-left zone takes room from the zone below it. The edge
    // moves in every zone that holds it and overlaps a zone that moves, also
    // in the bottom-right zone, which touches neither of the two. The zones
    // still tile the screen with no overlap and no hole.
    void testEnforceMinSizesPairwiseFallbackMovesTheWholeEdge()
    {
        // The zones: the main zone, the bottom-right zone, the short zone, the
        // donor below the short zone, and the top-right zone. The bottom-right
        // zone comes before the top-right zone, so it is found only through
        // the top-right zone. The second set gives the bottom-right zone a
        // minimum: it moves with the edge, so it limits the steal, although
        // the donor has more room to give. It comes before the short zone, so
        // a steal past its minimum would not be undone in the same round.
        struct Case
        {
            std::array<QSize, 5> mins;
            std::array<QRect, 5> expected;
        };
        const std::array<Case, 2> cases = {{
            {{QSize(0, 0), QSize(0, 0), QSize(0, 600), QSize(0, 0), QSize(0, 0)},
             {QRect(0, 0, 500, 1200), QRect(1500, 600, 1000, 600), QRect(500, 0, 500, 600), QRect(500, 600, 1000, 600),
              QRect(1000, 0, 1500, 600)}},
            {{QSize(0, 0), QSize(0, 750), QSize(0, 600), QSize(0, 0), QSize(0, 0)},
             {QRect(0, 0, 500, 1200), QRect(1500, 450, 1000, 750), QRect(500, 0, 500, 450), QRect(500, 450, 1000, 750),
              QRect(1000, 0, 1500, 450)}},
        }};
        for (const Case& c : cases) {
            std::array<QRect, 5> zones = {
                QRect(0, 0, 500, 1200),     QRect(1500, 400, 1000, 800), QRect(500, 0, 500, 400),
                QRect(500, 400, 1000, 800), QRect(1000, 0, 1500, 400),
            };
            enforceMinSizes(std::span<QRect>(zones), std::span<const QSize>(c.mins), 16, 0);
            const QRect screen(0, 0, 2500, 1200);
            qint64 area = 0;
            for (size_t a = 0; a < zones.size(); ++a) {
                QVERIFY2(screen.contains(zones[a]), qPrintable(QString::number(a)));
                area += static_cast<qint64>(zones[a].width()) * zones[a].height();
                for (size_t b = a + 1; b < zones.size(); ++b) {
                    QVERIFY2(!zones[a].intersects(zones[b]), qPrintable(QStringLiteral("%1 %2").arg(a).arg(b)));
                }
            }
            QCOMPARE(area, qint64{2500} * 1200);
            for (size_t a = 0; a < zones.size(); ++a) {
                QCOMPARE(zones[a], c.expected[a]);
            }
        }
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
