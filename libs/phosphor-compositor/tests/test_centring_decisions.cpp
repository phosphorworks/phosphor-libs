// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <QTest>
#include <PhosphorCompositor/CentringDecisions.h>

using PhosphorCompositor::CentringDecisions::commandStillInTile;
using PhosphorCompositor::CentringDecisions::decorationChangeMovesTileMinimum;
using PhosphorCompositor::CentringDecisions::TileHoldVerdict;
using PhosphorCompositor::CentringDecisions::tileHoldVerdict;

/**
 * @brief The centering pass's witness: whether the window's commanded origin
 *        still belongs to the tile its centering target names (F536), what a
 *        tile hold does with a commit (#1333), and whether a decoration change
 *        is reported as the tile's minimum.
 */
class TestCentringDecisions : public QObject
{
    Q_OBJECT

private:
    // A 400x300 tile at (100, 50), with gapless neighbors to its right at
    // (500, 50) and below at (100, 350).
    static QRectF zone()
    {
        return QRectF(100.0, 50.0, 400.0, 300.0);
    }

private Q_SLOTS:
    // A tile apply commands the zone origin.
    void zoneOrigin_inside()
    {
        QVERIFY(commandStillInTile(zone(), QPointF(100.0, 50.0)));
    }

    // A client that committed 300x200 is centered at (150, 100), inside.
    void centredOrigin_inside()
    {
        QVERIFY(commandStillInTile(zone(), QPointF(150.0, 100.0)));
    }

    // A move into the gapless neighbor to the right lands exactly on this
    // zone's right edge. The old witness grew the zone by a pixel on every
    // side and read it as still in this tile.
    void gaplessRightNeighbourOrigin_outside()
    {
        QVERIFY(!commandStillInTile(zone(), QPointF(500.0, 50.0)));
    }

    // The same for the gapless neighbor below.
    void gaplessBelowNeighbourOrigin_outside()
    {
        QVERIFY(!commandStillInTile(zone(), QPointF(100.0, 350.0)));
    }

    // A neighbor one pixel away also sat inside the old grown zone.
    void onePixelGapNeighbour_outside()
    {
        QVERIFY(!commandStillInTile(zone(), QPointF(501.0, 50.0)));
        QVERIFY(!commandStillInTile(zone(), QPointF(100.0, 351.0)));
    }

    // A pixel of rounding above or left of the zone origin still counts.
    void minusOneJitter_inside()
    {
        QVERIFY(commandStillInTile(zone(), QPointF(99.0, 49.0)));
        QVERIFY(commandStillInTile(zone(), QPointF(99.5, 50.0)));
    }

    // A tile at rest: a decoration change (a title-bar rule, a theme switch)
    // moves the frame minimum the engine models, and is reported.
    void decorationChange_restoredWindow_reported()
    {
        QVERIFY(decorationChangeMovesTileMinimum(/*requestedMaximized=*/false, /*maximizeOwnedByTiling=*/false));
    }

    // The user maximized a tile with borderless maximized windows on, so KWin
    // took the title bar off. Reporting the smaller minimum re-tiled the screen
    // and that batch cleared the maximize (discussion #1182).
    void decorationChange_userMaximize_notReported()
    {
        QVERIFY(!decorationChangeMovesTileMinimum(/*requestedMaximized=*/true, /*maximizeOwnedByTiling=*/false));
    }

    // A monocle stack or a column maximized to the edges keeps its maximize in
    // the tile, so the borderless decoration is the tile's and is reported.
    void decorationChange_tilingMaximize_reported()
    {
        QVERIFY(decorationChangeMovesTileMinimum(/*requestedMaximized=*/true, /*maximizeOwnedByTiling=*/true));
    }

    // Zen Browser's launch (#1333): it took its 1912x1166 tile at (4, 30),
    // then committed its saved 864 px width with no configure, and KWin kept
    // it centered on the old frame at (528, 30). KWin's commanded rect follows
    // the commit, so this is the client's own resize: the tile goes back.
    void tileHold_clientShrankItself_reasserts()
    {
        const QRectF tile(4.0, 30.0, 1912.0, 1166.0);
        const QRectF selfResized(528.0, 30.0, 864.0, 1166.0);
        QCOMPARE(tileHoldVerdict(tile, selfResized, selfResized, false), TileHoldVerdict::Reassert);
    }

    // A client that grows itself past its tile is put back the same way.
    void tileHold_clientGrewItself_reasserts()
    {
        const QRectF grown(50.0, 50.0, 500.0, 300.0);
        QCOMPARE(tileHoldVerdict(zone(), grown, grown, false), TileHoldVerdict::Reassert);
    }

    // A commit at the tile, or within the centering tolerance of it, keeps
    // the hold watching.
    void tileHold_fillsTile_keeps()
    {
        QCOMPARE(tileHoldVerdict(zone(), zone(), zone(), false), TileHoldVerdict::Keep);
        const QRectF rounded(100.0, 50.0, 397.0, 303.0);
        QCOMPARE(tileHoldVerdict(zone(), rounded, rounded, false), TileHoldVerdict::Keep);
    }

    // A request still in flight (KWin's maximize, its Expand Window verb)
    // commands another size than the commit. The client did not resize
    // itself, so the hold steps aside instead of fighting KWin.
    void tileHold_requestInFlight_drops()
    {
        const QRectF maximize(0.0, 0.0, 1920.0, 1200.0);
        QCOMPARE(tileHoldVerdict(zone(), maximize, zone(), false), TileHoldVerdict::Drop);
    }

    // The user owns the frame during a move or resize.
    void tileHold_userGesture_drops()
    {
        const QRectF resized(100.0, 50.0, 250.0, 300.0);
        QCOMPARE(tileHoldVerdict(zone(), resized, resized, true), TileHoldVerdict::Drop);
    }
};

QTEST_GUILESS_MAIN(TestCentringDecisions)
#include "test_centring_decisions.moc"
