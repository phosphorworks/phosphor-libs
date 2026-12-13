// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QPointF>
#include <QRectF>
#include <QtGlobal>

/**
 * @file centringdecisions.h
 * @brief The pure decisions of framecentering.cpp: whether the window's
 *        latest commanded origin still belongs to the tile its centering target
 *        names, what a tile hold does with a commit, and whether a decoration
 *        change moves the minimum the engine models for the tile. No KWin types, so the rows are unit tested; the
 *        callers read the live window.
 */

namespace PhosphorCompositor::CentringDecisions {

/// How far a committed frame may differ from its tile, on each axis, and
/// still count as filling it.
inline constexpr qreal MinCenteringDeltaPx = 3.0;

/// Whether @p commandedOrigin (the top-left of the window's moveResizeGeometry)
/// is still inside the tile @p zone. A tile apply and every refusing or
/// oversized commit keep the origin at the zone origin, a centered commit moves
/// it right and down by less than half the zone, and a pixel of rounding either
/// way is tolerated. The far edges are excluded: a gapless neighbor zone
/// starts exactly there, so a script or KWin move into it reads as leaving this
/// tile (F536). QRectF::contains counts its edges, so the zone is shifted by one
/// pixel up and left rather than grown.
inline bool commandStillInTile(const QRectF& zone, const QPointF& commandedOrigin)
{
    return zone.adjusted(-1.0, -1.0, -1.0, -1.0).contains(commandedOrigin);
}

/// What a tile hold (TilingHandler::m_tileHoldZones) does with a frame commit.
enum class TileHoldVerdict {
    Keep, ///< the window still fills its tile: keep watching
    Reassert, ///< the client resized itself away from the tile: command the tile again, once
    Drop, ///< something other than the client owns the frame now: stop watching
};

/// The verdict for a commit of @p actual on a Wayland window that accepted its
/// tile @p zone. KWin emits no request for a client's own commit, so a commit
/// that arrives with KWin's moveResizeGeometry (@p commanded) at the committed
/// size is the client resizing itself. Zen Browser does that right after it
/// accepts its first tile: it commits its saved size, KWin keeps it centered on
/// the old frame, and the tile is lost until the next command (issue #1333).
/// A commanded size that differs from the commit is a request still in flight,
/// which only KWin or the user can have made (the effect's own commands come
/// through its apply and drop the hold), so the hold steps aside. So does a
/// user move or resize (@p userGesture). A size within MinCenteringDeltaPx of
/// the tile on both axes is the tile.
inline TileHoldVerdict tileHoldVerdict(const QRectF& zone, const QRectF& commanded, const QRectF& actual,
                                       bool userGesture)
{
    if (userGesture) {
        return TileHoldVerdict::Drop;
    }
    if (qAbs(commanded.width() - actual.width()) > 1.0 || qAbs(commanded.height() - actual.height()) > 1.0) {
        return TileHoldVerdict::Drop;
    }
    if (qAbs(zone.width() - actual.width()) <= MinCenteringDeltaPx
        && qAbs(zone.height() - actual.height()) <= MinCenteringDeltaPx) {
        return TileHoldVerdict::Keep;
    }
    return TileHoldVerdict::Reassert;
}

/// Whether a decoration change on a tiled window is one the engine's minimum
/// should follow. The minimum is reported as a FRAME size, the client's minimum
/// inside the decoration, so it only describes the tile while the decoration is
/// the one the tile wears. KWin's borderless maximized windows option takes the
/// decoration off for a full maximize and puts it back on the restore. A
/// maximize the user asked for (@p requestedMaximized without
/// @p maximizeOwnedByTiling) is not the tile's state when its decoration
/// changes. On a tiling screen the next batch clears it. On a scrolling screen
/// the interception hands it to the engine, and the batch that answers makes
/// it the column's maximize. Its poll then reports the minimum, or the
/// decoration change does when the title bar comes off after that batch.
/// Either way the minimum without the title bar is not one to report before
/// that batch. Reported, the changed minimum re-tiled the screen and that
/// batch cleared the maximize the user had just made, so the window jumped
/// straight back to its tile (discussion #1182). A maximize the tiling put on the window (a monocle
/// stack, a column maximized to the edges, or its own maximize write still in
/// progress) is the tile's state, and its decoration is the tile's.
inline constexpr bool decorationChangeMovesTileMinimum(bool requestedMaximized, bool maximizeOwnedByTiling)
{
    return !requestedMaximized || maximizeOwnedByTiling;
}

} // namespace PhosphorCompositor::CentringDecisions
