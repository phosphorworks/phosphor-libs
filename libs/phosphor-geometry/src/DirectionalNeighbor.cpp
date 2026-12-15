// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorGeometry/DirectionalNeighbor.h"

#include <QLatin1StringView>

#include <algorithm>
#include <cmath>
#include <limits>

namespace PhosphorGeometry {

std::optional<Direction> directionFromString(QStringView token)
{
    if (token == QLatin1String("left")) {
        return Direction::Left;
    }
    if (token == QLatin1String("right")) {
        return Direction::Right;
    }
    if (token == QLatin1String("up")) {
        return Direction::Up;
    }
    if (token == QLatin1String("down")) {
        return Direction::Down;
    }
    return std::nullopt;
}

namespace {

/// Overlap length of the intervals [a0,a1] and [b0,b1]; 0 when disjoint or
/// merely touching.
inline qreal spanOverlap(qreal a0, qreal a1, qreal b0, qreal b1) noexcept
{
    return std::max(qreal(0), std::min(a1, b1) - std::max(a0, b0));
}

template<Direction Dir>
int directionalNeighborImpl(const QRectF& focus, std::span<const QRectF> candidates, bool requireOverlap) noexcept
{
    constexpr bool horizontal = (Dir == Direction::Left || Dir == Direction::Right);
    constexpr bool forward = (Dir == Direction::Right || Dir == Direction::Down);

    const qreal focusLeft = focus.left();
    const qreal focusRight = focus.right();
    const qreal focusTop = focus.top();
    const qreal focusBottom = focus.bottom();
    if (std::isnan(focusLeft) || std::isnan(focusRight) || std::isnan(focusTop) || std::isnan(focusBottom)) {
        return -1;
    }
    const qreal focusCenterX = focusLeft + focus.width() * qreal(0.5);
    const qreal focusCenterY = focusTop + focus.height() * qreal(0.5);

    // Primary-axis tie tolerance, scaled to the focus size so one primitive
    // serves absolute-pixel rects and normalized [0,1] rects alike.
    const qreal eps = std::max({focus.width(), focus.height(), qreal(1e-9)}) * qreal(1e-4);

    int bestIndex = -1;
    bool bestOverlaps = false;
    qreal bestGap = std::numeric_limits<qreal>::max();
    qreal bestPerp = std::numeric_limits<qreal>::max();
    qreal bestAxis = std::numeric_limits<qreal>::max();

    const size_t count = std::min(candidates.size(), static_cast<size_t>(std::numeric_limits<int>::max()));
    for (size_t i = 0; i < count; ++i) {
        const QRectF& c = candidates[i];
        const qreal cLeft = c.left();
        const qreal cTop = c.top();
        const qreal ccx = cLeft + c.width() * qreal(0.5);
        const qreal ccy = cTop + c.height() * qreal(0.5);

        qreal gap = 0;
        qreal perp = 0;
        qreal axis = 0;
        bool overlaps = false;

        if constexpr (horizontal) {
            // In-direction filter on the travel (x) axis. Rejects same-center
            // candidates and travel-axis NaN coordinates in one comparison.
            if constexpr (forward) {
                if (!(ccx > focusCenterX)) {
                    continue;
                }
            } else {
                if (!(ccx < focusCenterX)) {
                    continue;
                }
            }
            const qreal cBottom = cTop + c.height();
            if (std::isnan(cTop) || std::isnan(cBottom)) {
                continue;
            }
            overlaps = spanOverlap(focusTop, focusBottom, cTop, cBottom) > qreal(0);
            if (!overlaps && (requireOverlap || bestOverlaps)) {
                continue;
            }
            if constexpr (forward) {
                gap = cLeft - focusRight;
                axis = ccx - focusCenterX;
            } else {
                gap = focusLeft - (cLeft + c.width());
                axis = focusCenterX - ccx;
            }
            perp = std::abs(ccy - focusCenterY);
        } else {
            if constexpr (forward) {
                if (!(ccy > focusCenterY)) {
                    continue;
                }
            } else {
                if (!(ccy < focusCenterY)) {
                    continue;
                }
            }
            const qreal cRight = cLeft + c.width();
            if (std::isnan(cLeft) || std::isnan(cRight)) {
                continue;
            }
            overlaps = spanOverlap(focusLeft, focusRight, cLeft, cRight) > qreal(0);
            if (!overlaps && (requireOverlap || bestOverlaps)) {
                continue;
            }
            if constexpr (forward) {
                gap = cTop - focusBottom;
                axis = ccy - focusCenterY;
            } else {
                gap = focusTop - (cTop + c.height());
                axis = focusCenterY - ccy;
            }
            perp = std::abs(ccx - focusCenterX);
        }

        // Clamp negative gaps for primary-axis-overlapping rects so they rank
        // by perpendicular distance and then travel-axis center distance.
        gap = std::max(qreal(0), gap);

        bool better = false;
        if (overlaps != bestOverlaps) {
            better = overlaps;
        } else if (gap < bestGap - eps) {
            better = true;
        } else if (gap <= bestGap + eps) {
            if (perp < bestPerp - eps) {
                better = true;
            } else if (perp <= bestPerp + eps && axis < bestAxis - eps) {
                better = true;
            }
        }

        if (better) {
            bestIndex = static_cast<int>(i);
            bestOverlaps = overlaps;
            bestGap = gap;
            bestPerp = perp;
            bestAxis = axis;
        }
    }

    return bestIndex;
}

template<Direction Edge>
int edgeMostRectImpl(std::span<const QRectF> candidates) noexcept
{
    int best = -1;
    qreal bestPrimary = 0;
    qreal bestSecondary = 0;

    const size_t count = std::min(candidates.size(), static_cast<size_t>(std::numeric_limits<int>::max()));
    for (size_t i = 0; i < count; ++i) {
        const QRectF& r = candidates[i];
        qreal primary = 0;
        qreal secondary = 0;
        if constexpr (Edge == Direction::Left) {
            primary = -r.left();
            secondary = -r.right();
        } else if constexpr (Edge == Direction::Right) {
            primary = r.right();
            secondary = r.left();
        } else if constexpr (Edge == Direction::Up) {
            primary = -r.top();
            secondary = -r.bottom();
        } else {
            primary = r.bottom();
            secondary = r.top();
        }

        if (std::isnan(r.left()) || std::isnan(r.right()) || std::isnan(r.top()) || std::isnan(r.bottom())) {
            continue;
        }
        if (best < 0 || primary > bestPrimary || (primary == bestPrimary && secondary > bestSecondary)) {
            best = static_cast<int>(i);
            bestPrimary = primary;
            bestSecondary = secondary;
        }
    }
    return best;
}

} // namespace

namespace detail {

int directionalNeighborSpan(const QRectF& focus, std::span<const QRectF> candidates, Direction direction,
                            bool requireOverlap)
{
    if (candidates.empty()) {
        return -1;
    }
    switch (direction) {
    case Direction::Left:
        return directionalNeighborImpl<Direction::Left>(focus, candidates, requireOverlap);
    case Direction::Right:
        return directionalNeighborImpl<Direction::Right>(focus, candidates, requireOverlap);
    case Direction::Up:
        return directionalNeighborImpl<Direction::Up>(focus, candidates, requireOverlap);
    case Direction::Down:
        return directionalNeighborImpl<Direction::Down>(focus, candidates, requireOverlap);
    }
    return -1;
}

int edgeMostRectSpan(std::span<const QRectF> candidates, Direction edge)
{
    if (candidates.empty()) {
        return -1;
    }
    switch (edge) {
    case Direction::Left:
        return edgeMostRectImpl<Direction::Left>(candidates);
    case Direction::Right:
        return edgeMostRectImpl<Direction::Right>(candidates);
    case Direction::Up:
        return edgeMostRectImpl<Direction::Up>(candidates);
    case Direction::Down:
        return edgeMostRectImpl<Direction::Down>(candidates);
    }
    return -1;
}

} // namespace detail

int directionalNeighbor(const QRectF& focus, const QList<QRectF>& candidates, Direction direction, bool requireOverlap)
{
    return detail::directionalNeighborSpan(
        focus, std::span<const QRectF>(candidates.constData(), static_cast<size_t>(candidates.size())), direction,
        requireOverlap);
}

int edgeMostRect(const QList<QRectF>& candidates, Direction edge)
{
    return detail::edgeMostRectSpan(
        std::span<const QRectF>(candidates.constData(), static_cast<size_t>(candidates.size())), edge);
}

int neighborDesktopInDirection(int currentDesktop, int desktopCount, int rows, Direction direction)
{
    if (desktopCount < 1 || currentDesktop < 1 || currentDesktop > desktopCount) {
        return 0;
    }
    const int r = std::max(1, rows);
    // Row-major grid; the last row may be partial.
    const int columns = (desktopCount + r - 1) / r;
    const int index = currentDesktop - 1;
    int row = index / columns;
    int col = index % columns;

    switch (direction) {
    case Direction::Left:
        col -= 1;
        break;
    case Direction::Right:
        col += 1;
        break;
    case Direction::Up:
        row -= 1;
        break;
    case Direction::Down:
        row += 1;
        break;
    }

    // Off the grid (edge, or a horizontal move that would wrap onto another
    // row) → no neighbor.
    if (row < 0 || row >= r || col < 0 || col >= columns) {
        return 0;
    }
    const int target = row * columns + col;
    // A missing cell on a partial last row is also "no neighbor".
    if (target >= desktopCount) {
        return 0;
    }
    return target + 1;
}

} // namespace PhosphorGeometry
