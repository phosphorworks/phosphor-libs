// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorGeometry/GeometryUtils.h>
#include <PhosphorGeometry/JsonKeys.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory_resource>
#include <vector>

namespace PhosphorGeometry {

QRectF availableAreaToOverlayCoordinates(const QRectF& geometry, const QRect& overlayGeometry)
{
    return QRectF(geometry.x() - overlayGeometry.x(), geometry.y() - overlayGeometry.y(), geometry.width(),
                  geometry.height());
}

QRect snapToRect(const QRectF& rf)
{
    const int left = qRound(rf.x());
    const int top = qRound(rf.y());
    const int right = qRound(rf.x() + rf.width());
    const int bottom = qRound(rf.y() + rf.height());
    return QRect(left, top, std::max(0, right - left), std::max(0, bottom - top));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Boundary-based constraint solver for enforceMinSizes
// ═══════════════════════════════════════════════════════════════════════════════

namespace {

// Stack arena size for solveAxisBoundaries(). Fits up to 64 zones (128 axis
// boundaries) with zero heap allocations. Larger inputs spill to
// std::pmr::new_delete_resource() automatically.
constexpr size_t kAxisSolverStackBytes = 4096;

[[nodiscard]] inline int minDimAt(std::span<const QSize> minSizes, size_t index, bool horizontal) noexcept
{
    if (index >= minSizes.size()) {
        return 0;
    }
    const int dim = horizontal ? minSizes[index].width() : minSizes[index].height();
    return dim > 0 ? dim : 0;
}

bool solveAxisBoundaries(std::span<QRect> zones, std::span<const QSize> minSizes, bool horizontal, int gapThreshold)
{
    const size_t n = zones.size();
    if (n == 0) {
        return true;
    }

    alignas(std::max_align_t) std::array<std::byte, kAxisSolverStackBytes> stackBuf;
    std::pmr::monotonic_buffer_resource arena(stackBuf.data(), stackBuf.size(), std::pmr::new_delete_resource());

    std::pmr::vector<int> boundaries(&arena);
    boundaries.reserve(n * 2U);
    for (size_t i = 0; i < n; ++i) {
        const int lo = horizontal ? zones[i].left() : zones[i].top();
        const int hi = horizontal ? (zones[i].left() + zones[i].width()) : (zones[i].top() + zones[i].height());
        boundaries.push_back(lo);
        boundaries.push_back(hi);
    }
    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

    const size_t numBoundaries = boundaries.size();
    if (numBoundaries < 2U) {
        return true;
    }

    const size_t numColumns = numBoundaries - 1U;

    std::pmr::vector<size_t> zoneColumn(n, size_t{0}, &arena);
    std::pmr::vector<uint8_t> colOccupied(numColumns, uint8_t{0}, &arena);

    for (size_t i = 0; i < n; ++i) {
        const int lo = horizontal ? zones[i].left() : zones[i].top();
        const int hi = horizontal ? (zones[i].left() + zones[i].width()) : (zones[i].top() + zones[i].height());
        const auto it = std::lower_bound(boundaries.cbegin(), boundaries.cend(), lo);
        const size_t colStart = static_cast<size_t>(it - boundaries.cbegin());
        if (it == boundaries.cend() || *it != lo || colStart + 1U >= numBoundaries || boundaries[colStart + 1U] != hi) {
            return false;
        }
        zoneColumn[i] = colStart;
        colOccupied[colStart] = 1U;
    }

    std::pmr::vector<int> colMinDim(numColumns, 0, &arena);
    std::pmr::vector<uint8_t> colHasConstraint(numColumns, uint8_t{0}, &arena);

    for (size_t i = 0; i < n; ++i) {
        const size_t col = zoneColumn[i];
        const int md = minDimAt(minSizes, i, horizontal);
        if (md > colMinDim[col]) {
            colMinDim[col] = md;
        }
        if (md > 0) {
            colHasConstraint[col] = 1U;
        }
    }

    bool needsAdjustment = false;
    int totalMinDim = 0;
    for (size_t c = 0; c < numColumns; ++c) {
        const int currentDim = boundaries[c + 1U] - boundaries[c];
        if (colOccupied[c] == 0U) {
            if (currentDim > gapThreshold) {
                return false;
            }
            colMinDim[c] = currentDim;
        } else if (colHasConstraint[c] != 0U) {
            colMinDim[c] = std::max(colMinDim[c], GeometryDefaults::MinRectSizePx);
        } else {
            colMinDim[c] = std::max(colMinDim[c], 1);
        }
        if (currentDim < colMinDim[c]) {
            needsAdjustment = true;
        }
        totalMinDim += colMinDim[c];
    }
    if (!needsAdjustment) {
        return true;
    }

    const int totalSpace = boundaries.back() - boundaries.front();

    std::pmr::vector<int> newBoundaries(boundaries.cbegin(), boundaries.cend(), &arena);

    if (totalMinDim > totalSpace) {
        int constrainedTotal = 0;
        int unconstrainedCount = 0;
        for (size_t c = 0; c < numColumns; ++c) {
            if (colHasConstraint[c] != 0U) {
                constrainedTotal += colMinDim[c];
            } else {
                ++unconstrainedCount;
            }
        }

        newBoundaries[0] = boundaries.front();
        if (constrainedTotal <= totalSpace) {
            int remainder = totalSpace - constrainedTotal;
            int unconstrainedAllocated = 0;
            for (size_t c = 0; c < numColumns; ++c) {
                int allocated;
                if (colHasConstraint[c] != 0U) {
                    allocated = colMinDim[c];
                } else {
                    const int share =
                        (unconstrainedCount > 0) ? std::max(1, remainder / unconstrainedCount) : std::max(1, remainder);
                    allocated = std::min(share, remainder - unconstrainedAllocated);
                    allocated = std::max(1, allocated);
                    unconstrainedAllocated += allocated;
                    --unconstrainedCount;
                    remainder -= allocated;
                    unconstrainedCount = std::max(unconstrainedCount, 0);
                }
                newBoundaries[c + 1U] = newBoundaries[c] + allocated;
            }
        } else {
            int remaining = totalSpace;
            int remainingMin = totalMinDim;
            for (size_t c = 0; c < numColumns; ++c) {
                int allocated;
                if (remainingMin > 0) {
                    allocated = static_cast<int>(static_cast<qint64>(remaining) * colMinDim[c] / remainingMin);
                } else {
                    allocated = remaining;
                }
                allocated = std::max(1, std::min(allocated, remaining));
                remainingMin -= colMinDim[c];
                remaining -= allocated;
                newBoundaries[c + 1U] = newBoundaries[c] + allocated;
            }
        }
        newBoundaries[numColumns] = boundaries.back();
    } else {
        for (size_t c = 0; c < numColumns; ++c) {
            const int minPos = newBoundaries[c] + colMinDim[c];
            if (newBoundaries[c + 1U] < minPos) {
                newBoundaries[c + 1U] = minPos;
            }
        }

        if (newBoundaries[numColumns] > boundaries.back()) {
            newBoundaries[numColumns] = boundaries.back();
        }

        for (size_t c = numColumns; c-- > 0;) {
            const int maxPos = newBoundaries[c + 1U] - colMinDim[c];
            if (newBoundaries[c] > maxPos) {
                newBoundaries[c] = maxPos;
            }
        }

        if (newBoundaries[0] < boundaries.front()) {
            newBoundaries[0] = boundaries.front();
        }
    }

    for (size_t i = 0; i < n; ++i) {
        const size_t col = zoneColumn[i];
        const int newLo = newBoundaries[col];
        const int newHi = newBoundaries[col + 1U];
        if (horizontal) {
            zones[i].setLeft(newLo);
            zones[i].setWidth(newHi - newLo);
        } else {
            zones[i].setTop(newLo);
            zones[i].setHeight(newHi - newLo);
        }
    }

    return true;
}

void pairwiseFallback(std::span<QRect> zones, std::span<const QSize> minSizes, int gapThreshold, bool horizontal)
{
    const size_t n = zones.size();

    auto perpendicularOverlap = [&](size_t a, size_t b) -> bool {
        if (horizontal) {
            return zones[a].bottom() >= zones[b].top() && zones[b].bottom() >= zones[a].top();
        }
        return zones[a].right() >= zones[b].left() && zones[b].right() >= zones[a].left();
    };

    auto getDim = [&](size_t i) -> int {
        return horizontal ? zones[i].width() : zones[i].height();
    };

    auto getMinDim = [&](size_t i) -> int {
        return std::max(minDimAt(minSizes, i, horizontal), GeometryDefaults::MinRectSizePx);
    };

    auto applySteal = [&](size_t reqIdx, size_t donIdx, int delta, bool donorOnHighSide) {
        if (horizontal) {
            const int reqLeft = zones[reqIdx].left();
            const int reqRight = zones[reqIdx].right();
            const int donLeft = zones[donIdx].left();
            const int donRight = zones[donIdx].right();
            for (size_t k = 0; k < n; ++k) {
                if (donorOnHighSide) {
                    if (zones[k].right() == reqRight) {
                        zones[k].setRight(zones[k].right() + delta);
                    }
                    if (zones[k].left() == donLeft) {
                        zones[k].setLeft(zones[k].left() + delta);
                    }
                } else {
                    if (zones[k].left() == reqLeft) {
                        zones[k].setLeft(zones[k].left() - delta);
                    }
                    if (zones[k].right() == donRight) {
                        zones[k].setRight(zones[k].right() - delta);
                    }
                }
            }
        } else {
            const int reqTop = zones[reqIdx].top();
            const int reqBottom = zones[reqIdx].bottom();
            const int donTop = zones[donIdx].top();
            const int donBottom = zones[donIdx].bottom();
            for (size_t k = 0; k < n; ++k) {
                if (donorOnHighSide) {
                    if (zones[k].bottom() == reqBottom) {
                        zones[k].setBottom(zones[k].bottom() + delta);
                    }
                    if (zones[k].top() == donTop) {
                        zones[k].setTop(zones[k].top() + delta);
                    }
                } else {
                    if (zones[k].top() == reqTop) {
                        zones[k].setTop(zones[k].top() - delta);
                    }
                    if (zones[k].bottom() == donBottom) {
                        zones[k].setBottom(zones[k].bottom() - delta);
                    }
                }
            }
        }
    };

    constexpr int maxRounds = 10;
    for (int round = 0; round < maxRounds; ++round) {
        bool anyStolen = false;

        for (size_t i = 0; i < n; ++i) {
            int deficit = std::max(0, getMinDim(i) - getDim(i));
            if (deficit <= 0) {
                continue;
            }

            for (size_t j = 0; j < n && deficit > 0; ++j) {
                if (i == j || !perpendicularOverlap(i, j)) {
                    continue;
                }

                const int surplus = std::max(0, getDim(j) - getMinDim(j));
                if (surplus <= 0) {
                    continue;
                }

                bool donorOnHighSide = false;
                bool isAdjacent = false;

                if (horizontal) {
                    if (std::abs(zones[j].left() - (zones[i].left() + zones[i].width())) <= gapThreshold) {
                        donorOnHighSide = true;
                        isAdjacent = true;
                    } else if (std::abs(zones[i].left() - (zones[j].left() + zones[j].width())) <= gapThreshold) {
                        donorOnHighSide = false;
                        isAdjacent = true;
                    }
                } else {
                    if (std::abs(zones[j].top() - (zones[i].top() + zones[i].height())) <= gapThreshold) {
                        donorOnHighSide = true;
                        isAdjacent = true;
                    } else if (std::abs(zones[i].top() - (zones[j].top() + zones[j].height())) <= gapThreshold) {
                        donorOnHighSide = false;
                        isAdjacent = true;
                    }
                }

                if (!isAdjacent) {
                    continue;
                }

                int steal = std::min(deficit, surplus);

                for (size_t k = 0; k < n && steal > 0; ++k) {
                    if (k == i || k == j || !perpendicularOverlap(i, k)) {
                        continue;
                    }
                    if (horizontal) {
                        if (donorOnHighSide) {
                            if (zones[k].right() == zones[i].right() || zones[k].left() == zones[j].left()) {
                                continue;
                            }
                            const int clearance = zones[k].left() - (zones[i].left() + zones[i].width());
                            if (clearance >= 0 && clearance < steal) {
                                steal = clearance;
                            }
                        } else {
                            if (zones[k].left() == zones[i].left() || zones[k].right() == zones[j].right()) {
                                continue;
                            }
                            const int clearance = zones[i].left() - (zones[k].left() + zones[k].width());
                            if (clearance >= 0 && clearance < steal) {
                                steal = clearance;
                            }
                        }
                    } else {
                        if (donorOnHighSide) {
                            if (zones[k].bottom() == zones[i].bottom() || zones[k].top() == zones[j].top()) {
                                continue;
                            }
                            const int clearance = zones[k].top() - (zones[i].top() + zones[i].height());
                            if (clearance >= 0 && clearance < steal) {
                                steal = clearance;
                            }
                        } else {
                            if (zones[k].top() == zones[i].top() || zones[k].bottom() == zones[j].bottom()) {
                                continue;
                            }
                            const int clearance = zones[i].top() - (zones[k].top() + zones[k].height());
                            if (clearance >= 0 && clearance < steal) {
                                steal = clearance;
                            }
                        }
                    }
                }

                if (steal > 0) {
                    applySteal(i, j, steal, donorOnHighSide);
                    deficit -= steal;
                    anyStolen = true;
                }
            }
        }

        if (!anyStolen) {
            break;
        }
    }
}

inline char* appendLiteral(char* dst, QLatin1String s) noexcept
{
    std::memcpy(dst, s.data(), static_cast<size_t>(s.size()));
    return dst + s.size();
}

inline char* appendJsonIntField(char* dst, char* bufEnd, bool leadingComma, QLatin1String key, int value) noexcept
{
    if (leadingComma) {
        *dst++ = ',';
    }
    *dst++ = '"';
    dst = appendLiteral(dst, key);
    *dst++ = '"';
    *dst++ = ':';
    const auto [end, ec] = std::to_chars(dst, bufEnd, value);
    Q_ASSERT(ec == std::errc{});
    return end;
}

} // namespace

void enforceMinSizes(std::span<QRect> zones, std::span<const QSize> minSizes, int gapThreshold, int innerGap)
{
    if (zones.empty() || minSizes.empty()) {
        return;
    }

    const size_t n = zones.size();
    const size_t checkCount = std::min(n, minSizes.size());
    bool anyConstrained = false;
    for (size_t i = 0; i < checkCount; ++i) {
        if (minSizes[i].width() > 0 || minSizes[i].height() > 0) {
            anyConstrained = true;
            break;
        }
    }
    if (!anyConstrained) {
        return;
    }

    const bool widthSolved = solveAxisBoundaries(zones, minSizes, true, gapThreshold);
    if (!widthSolved) {
        pairwiseFallback(zones, minSizes, gapThreshold, true);
    } else {
        bool widthDeficit = false;
        for (size_t i = 0; i < checkCount; ++i) {
            const int mw = minSizes[i].width();
            if (mw > 0 && zones[i].width() < std::max(mw, GeometryDefaults::MinRectSizePx)) {
                widthDeficit = true;
                break;
            }
        }
        if (widthDeficit) {
            pairwiseFallback(zones, minSizes, gapThreshold, true);
        }
    }

    const bool heightSolved = solveAxisBoundaries(zones, minSizes, false, gapThreshold);
    if (!heightSolved) {
        pairwiseFallback(zones, minSizes, gapThreshold, false);
    } else {
        bool heightDeficit = false;
        for (size_t i = 0; i < checkCount; ++i) {
            const int mh = minSizes[i].height();
            if (mh > 0 && zones[i].height() < std::max(mh, GeometryDefaults::MinRectSizePx)) {
                heightDeficit = true;
                break;
            }
        }
        if (heightDeficit) {
            pairwiseFallback(zones, minSizes, gapThreshold, false);
        }
    }

    removeRectOverlaps(zones, minSizes, innerGap);
}

void enforceMinSizes(QVector<QRect>& zones, const QVector<QSize>& minSizes, int gapThreshold, int innerGap)
{
    if (zones.isEmpty() || minSizes.isEmpty()) {
        return;
    }
    enforceMinSizes(std::span<QRect>(zones.data(), static_cast<size_t>(zones.size())),
                    std::span<const QSize>(minSizes.constData(), static_cast<size_t>(minSizes.size())), gapThreshold,
                    innerGap);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Min-size-aware overlap removal (multi-pass convergence)
// ═══════════════════════════════════════════════════════════════════════════════

void removeRectOverlaps(std::span<QRect> zones, std::span<const QSize> minSizes, int innerGap)
{
    if (zones.size() < 2U) {
        return;
    }

    const size_t n = zones.size();
    const bool hasMinSizes = (minSizes.size() == n);

    constexpr int maxPasses = 5;
    for (int pass = 0; pass < maxPasses; ++pass) {
        bool changed = false;

        for (size_t i = 0; i < n; ++i) {
            int iTop = zones[i].top();
            int iBottom = zones[i].bottom();
            int iLeft = zones[i].left();
            int iRight = iLeft + zones[i].width();

            for (size_t j = i + 1U; j < n; ++j) {
                const int jTop = zones[j].top();
                const int jBottom = zones[j].bottom();
                if (iBottom < jTop || jBottom < iTop) {
                    continue;
                }
                const int jLeft = zones[j].left();
                const int jRight = jLeft + zones[j].width();
                const int overlapLeft = std::max(iLeft, jLeft);
                const int overlapRight = std::min(iRight, jRight);
                if (overlapLeft >= overlapRight) {
                    continue;
                }

                const size_t leftIdx = (iLeft <= jLeft) ? i : j;
                const size_t rightIdx = (leftIdx == i) ? j : i;

                int leftMinW = GeometryDefaults::MinRectSizePx;
                int rightMinW = GeometryDefaults::MinRectSizePx;
                if (hasMinSizes) {
                    if (minSizes[leftIdx].width() > 0) {
                        leftMinW = std::max(leftMinW, minSizes[leftIdx].width());
                    }
                    if (minSizes[rightIdx].width() > 0) {
                        rightMinW = std::max(rightMinW, minSizes[rightIdx].width());
                    }
                }

                const int leftSurplus = std::max(0, zones[leftIdx].width() - leftMinW);
                const int rightSurplus = std::max(0, zones[rightIdx].width() - rightMinW);

                int boundary;
                const int overlapAmount = overlapRight - overlapLeft;

                if (leftSurplus + rightSurplus <= 0) {
                    boundary = (overlapLeft + overlapRight) / 2;
                } else {
                    const int leftShare = static_cast<int>(static_cast<qint64>(overlapAmount) * rightSurplus
                                                           / (leftSurplus + rightSurplus));
                    boundary = overlapLeft + leftShare;
                }

                const int leftExclusiveRight = zones[leftIdx].left() + leftMinW;
                boundary = std::max(boundary, leftExclusiveRight);
                const int rightMaxLeft = (zones[rightIdx].left() + zones[rightIdx].width()) - rightMinW;
                boundary = std::min(boundary, rightMaxLeft);

                int leftBound = boundary;
                int rightBound = boundary;
                if (innerGap > 0) {
                    const int halfGap = innerGap / 2;
                    const int candidateLeft = boundary - halfGap;
                    const int candidateRight = boundary + (innerGap - halfGap);
                    if ((candidateLeft - zones[leftIdx].left()) >= leftMinW
                        && ((zones[rightIdx].left() + zones[rightIdx].width()) - candidateRight) >= rightMinW) {
                        leftBound = candidateLeft;
                        rightBound = candidateRight;
                    }
                }

                const int newLeftWidth = leftBound - zones[leftIdx].left();
                const int newRightWidth = (zones[rightIdx].left() + zones[rightIdx].width()) - rightBound;

                if (newLeftWidth > 0 && newRightWidth > 0) {
                    zones[leftIdx].setWidth(newLeftWidth);
                    zones[rightIdx].setLeft(rightBound);
                    zones[rightIdx].setWidth(newRightWidth);
                    iLeft = zones[i].left();
                    iRight = iLeft + zones[i].width();
                    changed = true;
                }
            }
        }

        for (size_t i = 0; i < n; ++i) {
            int iLeft = zones[i].left();
            int iRight = zones[i].right();
            int iTop = zones[i].top();
            int iBottom = iTop + zones[i].height();

            for (size_t j = i + 1U; j < n; ++j) {
                const int jLeft = zones[j].left();
                const int jRight = zones[j].right();
                if (iRight < jLeft || jRight < iLeft) {
                    continue;
                }
                const int jTop = zones[j].top();
                const int jBottom = jTop + zones[j].height();
                const int overlapTop = std::max(iTop, jTop);
                const int overlapBottom = std::min(iBottom, jBottom);
                if (overlapTop >= overlapBottom) {
                    continue;
                }

                const size_t topIdx = (iTop <= jTop) ? i : j;
                const size_t bottomIdx = (topIdx == i) ? j : i;

                int topMinH = GeometryDefaults::MinRectSizePx;
                int bottomMinH = GeometryDefaults::MinRectSizePx;
                if (hasMinSizes) {
                    if (minSizes[topIdx].height() > 0) {
                        topMinH = std::max(topMinH, minSizes[topIdx].height());
                    }
                    if (minSizes[bottomIdx].height() > 0) {
                        bottomMinH = std::max(bottomMinH, minSizes[bottomIdx].height());
                    }
                }

                const int topSurplus = std::max(0, zones[topIdx].height() - topMinH);
                const int bottomSurplus = std::max(0, zones[bottomIdx].height() - bottomMinH);

                int boundary;
                const int overlapAmount = overlapBottom - overlapTop;

                if (topSurplus + bottomSurplus <= 0) {
                    boundary = (overlapTop + overlapBottom) / 2;
                } else {
                    const int topShare = static_cast<int>(static_cast<qint64>(overlapAmount) * bottomSurplus
                                                          / (topSurplus + bottomSurplus));
                    boundary = overlapTop + topShare;
                }

                const int topExclusiveBottom = zones[topIdx].top() + topMinH;
                boundary = std::max(boundary, topExclusiveBottom);
                const int bottomMaxTop = (zones[bottomIdx].top() + zones[bottomIdx].height()) - bottomMinH;
                boundary = std::min(boundary, bottomMaxTop);

                int topBound = boundary;
                int bottomBound = boundary;
                if (innerGap > 0) {
                    const int halfGap = innerGap / 2;
                    const int candidateTop = boundary - halfGap;
                    const int candidateBottom = boundary + (innerGap - halfGap);
                    if ((candidateTop - zones[topIdx].top()) >= topMinH
                        && ((zones[bottomIdx].top() + zones[bottomIdx].height()) - candidateBottom) >= bottomMinH) {
                        topBound = candidateTop;
                        bottomBound = candidateBottom;
                    }
                }

                const int newTopHeight = topBound - zones[topIdx].top();
                const int newBottomHeight = (zones[bottomIdx].top() + zones[bottomIdx].height()) - bottomBound;

                if (newTopHeight > 0 && newBottomHeight > 0) {
                    zones[topIdx].setHeight(newTopHeight);
                    zones[bottomIdx].setTop(bottomBound);
                    zones[bottomIdx].setHeight(newBottomHeight);
                    iTop = zones[i].top();
                    iBottom = iTop + zones[i].height();
                    changed = true;
                }
            }
        }

        if (!changed) {
            break;
        }
    }
}

void removeRectOverlaps(QVector<QRect>& zones, const QVector<QSize>& minSizes, int innerGap)
{
    if (zones.size() < 2) {
        return;
    }
    removeRectOverlaps(std::span<QRect>(zones.data(), static_cast<size_t>(zones.size())),
                       std::span<const QSize>(minSizes.constData(), static_cast<size_t>(minSizes.size())), innerGap);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Position-only bounds clamp
// ═══════════════════════════════════════════════════════════════════════════════

void clampZonesToScreen(std::span<QRect> zones, std::span<const QSize> minSizes, const QRect& screen)
{
    if (!screen.isValid() || zones.empty()) {
        return;
    }
    const int screenLeft = screen.x();
    const int screenTop = screen.y();
    const int screenRight = screen.x() + screen.width();
    const int screenBottom = screen.y() + screen.height();

    for (size_t i = 0; i < zones.size(); ++i) {
        QRect& zone = zones[i];
        const QSize ms = (i < minSizes.size()) ? minSizes[i] : QSize(0, 0);
        const int effW = std::max(zone.width(), std::max(0, ms.width()));
        const int effH = std::max(zone.height(), std::max(0, ms.height()));

        if (zone.x() + effW > screenRight) {
            zone.moveLeft(std::max(screenLeft, screenRight - effW));
        }
        if (zone.y() + effH > screenBottom) {
            zone.moveTop(std::max(screenTop, screenBottom - effH));
        }
        if (zone.x() < screenLeft) {
            zone.moveLeft(screenLeft);
        }
        if (zone.y() < screenTop) {
            zone.moveTop(screenTop);
        }
    }
}

void clampZonesToScreen(QVector<QRect>& zones, const QVector<QSize>& minSizes, const QRect& screen)
{
    if (!screen.isValid() || zones.isEmpty()) {
        return;
    }
    clampZonesToScreen(std::span<QRect>(zones.data(), static_cast<size_t>(zones.size())),
                       std::span<const QSize>(minSizes.constData(), static_cast<size_t>(minSizes.size())), screen);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Utilities
// ═══════════════════════════════════════════════════════════════════════════════

QString rectToJson(const QRect& rect)
{
    // Format compact JSON directly on the stack in QJsonObject's sorted key
    // order (height, width, x, y).
    constexpr size_t kMaxIntChars = static_cast<size_t>(std::numeric_limits<int>::digits10) + 2U;
    constexpr size_t kKeysBytes =
        static_cast<size_t>(JsonKeys::Height.size() + JsonKeys::Width.size() + JsonKeys::X.size() + JsonKeys::Y.size());
    // Braces (2) + 4 * (`"` + `"` + `:`) (12) + 3 commas (3) = 17 delimiter bytes.
    constexpr size_t kMaxEncodedBytes = 17U + kKeysBytes + 4U * kMaxIntChars;
    std::array<char, 96> buf;
    static_assert(kMaxEncodedBytes <= sizeof(buf), "rectToJson stack buffer too small");

    char* p = buf.data();
    char* const fieldEnd = buf.data() + buf.size() - 1U;
    *p++ = '{';
    p = appendJsonIntField(p, fieldEnd, false, JsonKeys::Height, rect.height());
    p = appendJsonIntField(p, fieldEnd, true, JsonKeys::Width, rect.width());
    p = appendJsonIntField(p, fieldEnd, true, JsonKeys::X, rect.x());
    p = appendJsonIntField(p, fieldEnd, true, JsonKeys::Y, rect.y());
    *p++ = '}';
    return QString::fromLatin1(buf.data(), static_cast<qsizetype>(p - buf.data()));
}

QRect insetRect(const QRect& rect, int inset)
{
    if (inset <= 0 || rect.isEmpty()) {
        return rect;
    }
    QRect r = rect.adjusted(inset, inset, -inset, -inset);
    // Degenerate clamp: a rect too small to absorb 2*inset keeps a >= 1 px
    // extent rather than collapsing to an empty or inverted rect.
    if (r.width() < 1) {
        r.setWidth(1);
    }
    if (r.height() < 1) {
        r.setHeight(1);
    }
    return r;
}

} // namespace PhosphorGeometry
