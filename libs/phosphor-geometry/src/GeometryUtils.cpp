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

// Stack arena size for pairwiseFallback(): the relay requests, the relay
// chains, the moved-zone marks and their worklist (fourteen ints and four
// flags per zone, about 60 bytes) fit about 64 zones with zero heap
// allocations. Larger inputs spill to std::pmr::new_delete_resource()
// automatically.
constexpr size_t kPairwiseStackBytes = 4096;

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

    // Relay: a neighbor that sits at its own minimum cannot give room, but it
    // can take room from its next neighbor on the same side and pass it on
    // the next round. A stack of zones whose middle zone is at its minimum
    // then still feeds a short zone from the zone past it. relayWant[k] is
    // the room zone k takes this round, from the side relayHigh[k] names,
    // for the zone relayFor[k]. nextWant, nextHigh and nextFor collect the
    // requests for the next round.
    alignas(std::max_align_t) std::array<std::byte, kPairwiseStackBytes> stackBuf;
    std::pmr::monotonic_buffer_resource arena(stackBuf.data(), stackBuf.size(), std::pmr::new_delete_resource());
    std::pmr::vector<int> relayWant(n, 0, &arena);
    std::pmr::vector<uint8_t> relayHigh(n, uint8_t{0}, &arena);
    std::pmr::vector<int> relayFor(n, -1, &arena);
    std::pmr::vector<int> nextWant(n, 0, &arena);
    std::pmr::vector<uint8_t> nextHigh(n, uint8_t{0}, &arena);
    std::pmr::vector<int> nextFor(n, -1, &arena);

    // The edges of a zone along the axis, inclusive as QRect gives them.
    const auto lowEdge = [&](size_t k) -> int {
        return horizontal ? zones[k].left() : zones[k].top();
    };
    const auto highEdge = [&](size_t k) -> int {
        return horizontal ? zones[k].right() : zones[k].bottom();
    };

    // The zones a steal moves. The requester's side of the edge grows and the
    // donor's side shrinks. A zone moves with the edge when it sits across the
    // edge from a zone that moves, within the gap threshold, and overlaps it:
    // else the two would overlap, or leave a hole. The search repeats, so a
    // zone two steps away moves too. A zone in another column (or row) that
    // only lines up with the edge keeps its rect. Each moved zone keeps its
    // own gap, as the edge shifts the same amount in all of them. moved[k] is
    // 0 for a zone that stays, 1 on the requester's side and 2 on the donor's
    // side.
    constexpr uint8_t kStays = 0;
    constexpr uint8_t kRequesterSide = 1;
    constexpr uint8_t kDonorSide = 2;
    std::pmr::vector<uint8_t> moved(n, kStays, &arena);
    // Whether zone k sits across the edge from zone m, on the low side of it
    // when @p kOnLowSide.
    const auto acrossFrom = [&](size_t k, size_t m, bool kOnLowSide) -> bool {
        const int gap = kOnLowSide ? lowEdge(m) - (highEdge(k) + 1) : lowEdge(k) - (highEdge(m) + 1);
        return std::abs(gap) <= gapThreshold && perpendicularOverlap(k, m);
    };
    // A worklist of the zones that move: each zone that joins is checked once
    // against the zones that still stay, so one call costs O(moved * n).
    std::pmr::vector<int> movedWork(&arena);
    movedWork.reserve(n);
    const auto collectMoved = [&](size_t reqIdx, size_t donIdx, bool donorOnHighSide) {
        std::fill(moved.begin(), moved.end(), kStays);
        moved[reqIdx] = kRequesterSide;
        moved[donIdx] = kDonorSide;
        movedWork.clear();
        movedWork.push_back(static_cast<int>(reqIdx));
        movedWork.push_back(static_cast<int>(donIdx));
        // The requester's side is the low side when the donor is on the high side.
        const bool requesterOnLowSide = donorOnHighSide;
        while (!movedWork.empty()) {
            const auto m = static_cast<size_t>(movedWork.back());
            movedWork.pop_back();
            const uint8_t side = (moved[m] == kRequesterSide) ? kDonorSide : kRequesterSide;
            const bool kOnLowSide = (side == kRequesterSide) == requesterOnLowSide;
            for (size_t k = 0; k < n; ++k) {
                if (moved[k] == kStays && acrossFrom(k, m, kOnLowSide)) {
                    moved[k] = side;
                    movedWork.push_back(static_cast<int>(k));
                }
            }
        }
    };

    // The largest part of @p steal that keeps every moved zone on the donor's
    // side at its minimum and keeps every moved zone on the requester's side
    // clear of a zone that stays.
    const auto stealLimit = [&](bool donorOnHighSide, int steal) -> int {
        for (size_t k = 0; k < n && steal > 0; ++k) {
            if (moved[k] == kDonorSide) {
                steal = std::min(steal, std::max(0, getDim(k) - getMinDim(k)));
            }
        }
        for (size_t a = 0; a < n && steal > 0; ++a) {
            if (moved[a] != kRequesterSide) {
                continue;
            }
            for (size_t k = 0; k < n && steal > 0; ++k) {
                if (moved[k] != kStays || !perpendicularOverlap(a, k)) {
                    continue;
                }
                const int clearance = donorOnHighSide ? lowEdge(k) - (highEdge(a) + 1) : lowEdge(a) - (highEdge(k) + 1);
                if (clearance >= 0 && clearance < steal) {
                    steal = clearance;
                }
            }
        }
        return steal;
    };

    // Moves the edge by @p delta toward the donor in every zone that moves.
    const auto applySteal = [&](int delta, bool donorOnHighSide) {
        for (size_t k = 0; k < n; ++k) {
            if (moved[k] == kStays) {
                continue;
            }
            // The requester's side moves its edge that faces the donor, and
            // the donor's side the edge that faces the requester. Both go
            // toward the donor.
            const bool movesHighEdge = (moved[k] == kRequesterSide) == donorOnHighSide;
            const int shift = donorOnHighSide ? delta : -delta;
            if (horizontal) {
                if (movesHighEdge) {
                    zones[k].setRight(zones[k].right() + shift);
                } else {
                    zones[k].setLeft(zones[k].left() + shift);
                }
            } else {
                if (movesHighEdge) {
                    zones[k].setBottom(zones[k].bottom() + shift);
                } else {
                    zones[k].setTop(zones[k].top() + shift);
                }
            }
        }
    };

    // The relay chains. A zone k with relayWant[k] > 0 takes room for the
    // zone relayFor[k], so the requests form a forest: each short zone is a
    // root, and the zones that relay for a zone are its children. Two short
    // zones side by side ask each other, so a request can also close a
    // cycle. One pass over the forest gives, for each zone:
    // - relayed[k]: the room that the zones relaying for k hold for it. The
    //   relays across one edge of k move together in a steal, so that edge
    //   gives no more than the smallest of them holds. A short zone can have
    //   relays across both of its edges, and the two edges add up.
    // - held[k]: the room that k holds for its own requester: its surplus and
    //   relayed[k]. A short zone holds nothing for another zone, because the
    //   room its relays bring is for itself.
    // - need[k]: the new room that k still needs: its own deficit, or the
    //   relayed room it has yet to take, less relayed[k]. A relay needs no
    //   more than its requester, up the chain. So a zone that asks a
    //   neighbor on each side gets the room from one of them: the other side
    //   finds the need covered and takes nothing.
    // A cycle adds no room: the pass stops where it meets a zone again.
    // A steal or a spent request changes the chains, and the next relay
    // that reads them runs the pass again.
    std::pmr::vector<int> firstRelay(n, -1, &arena);
    std::pmr::vector<int> nextRelay(n, -1, &arena);
    std::pmr::vector<int> cursor(n, -1, &arena);
    std::pmr::vector<int> relayed(n, 0, &arena);
    // The smallest room that a relay across the low (high) edge of a zone
    // holds, or -1 while the zone has no relay there.
    std::pmr::vector<int> lowEdgeRoom(n, -1, &arena);
    std::pmr::vector<int> highEdgeRoom(n, -1, &arena);
    std::pmr::vector<int> held(n, 0, &arena);
    std::pmr::vector<int> need(n, 0, &arena);
    std::pmr::vector<int> walk(&arena);
    walk.reserve(n);
    std::pmr::vector<uint8_t> visit(n, uint8_t{0}, &arena);
    constexpr uint8_t kUnseen = 0;
    constexpr uint8_t kOnPath = 1;
    constexpr uint8_t kDone = 2;
    const auto isShort = [&](size_t k) -> bool {
        return getDim(k) < getMinDim(k);
    };
    const auto surplusOf = [&](size_t k) -> int {
        return std::max(0, getDim(k) - getMinDim(k));
    };
    // Relay c of zone k holds @p room. relayHigh[c] says that c sits across
    // the high edge of k: it takes from its own high side, away from k.
    const auto addEdgeRoom = [&](size_t k, size_t c, int room) {
        int& edge = relayHigh[c] != 0U ? highEdgeRoom[k] : lowEdgeRoom[k];
        edge = edge < 0 ? room : std::min(edge, room);
    };
    const auto computeChains = [&]() {
        std::fill(firstRelay.begin(), firstRelay.end(), -1);
        for (size_t k = 0; k < n; ++k) {
            const int r = relayFor[k];
            if (relayWant[k] > 0 && r >= 0 && static_cast<size_t>(r) != k) {
                nextRelay[k] = firstRelay[static_cast<size_t>(r)];
                firstRelay[static_cast<size_t>(r)] = static_cast<int>(k);
            }
        }
        // held and relayed, children before parents.
        std::fill(visit.begin(), visit.end(), kUnseen);
        for (size_t root = 0; root < n; ++root) {
            if (visit[root] != kUnseen) {
                continue;
            }
            walk.clear();
            walk.push_back(static_cast<int>(root));
            visit[root] = kOnPath;
            lowEdgeRoom[root] = -1;
            highEdgeRoom[root] = -1;
            cursor[root] = firstRelay[root];
            while (!walk.empty()) {
                const auto k = static_cast<size_t>(walk.back());
                const int child = cursor[k];
                if (child >= 0) {
                    const auto c = static_cast<size_t>(child);
                    cursor[k] = nextRelay[c];
                    if (visit[c] == kUnseen) {
                        visit[c] = kOnPath;
                        lowEdgeRoom[c] = -1;
                        highEdgeRoom[c] = -1;
                        cursor[c] = firstRelay[c];
                        walk.push_back(child);
                    } else {
                        // A zone on the current path closes a cycle. It is a
                        // short zone, which holds no room for another zone.
                        addEdgeRoom(k, c, visit[c] == kDone ? held[c] : 0);
                    }
                    continue;
                }
                walk.pop_back();
                relayed[k] = std::max(0, lowEdgeRoom[k]) + std::max(0, highEdgeRoom[k]);
                held[k] = isShort(k) ? 0 : surplusOf(k) + relayed[k];
                visit[k] = kDone;
                if (!walk.empty()) {
                    addEdgeRoom(static_cast<size_t>(walk.back()), k, held[k]);
                }
            }
        }
        // need, parents before children.
        std::fill(visit.begin(), visit.end(), kUnseen);
        for (size_t start = 0; start < n; ++start) {
            if (visit[start] != kUnseen) {
                continue;
            }
            walk.clear();
            for (auto k = start;;) {
                visit[k] = kOnPath;
                walk.push_back(static_cast<int>(k));
                const int r = relayFor[k];
                if (isShort(k) || r < 0 || visit[static_cast<size_t>(r)] != kUnseen) {
                    break;
                }
                k = static_cast<size_t>(r);
            }
            for (auto it = walk.rbegin(); it != walk.rend(); ++it) {
                const auto k = static_cast<size_t>(*it);
                int value = isShort(k) ? getMinDim(k) - getDim(k) : relayWant[k] - surplusOf(k);
                value -= relayed[k];
                const int r = relayFor[k];
                if (!isShort(k) && r >= 0 && visit[static_cast<size_t>(r)] == kDone) {
                    value = std::min(value, need[static_cast<size_t>(r)]);
                }
                need[k] = value;
                visit[k] = kDone;
            }
        }
    };
    bool chainsStale = true;

    // Asks zone k to take @p rest from its far side next round, for the zone
    // @p requester on its low side (high side when @p high is false). A zone
    // keeps one request. A request from a short zone replaces a request from
    // a relay. A relay can ask for room that its own requester does not need,
    // and a short zone that lost to it would wait forever. Of two requests of
    // the same kind, the larger one stays.
    const auto askRelay = [&](size_t k, int rest, bool high, size_t requester) {
        const int prior = nextFor[k];
        if (prior >= 0) {
            const bool newShort = isShort(requester);
            const bool priorShort = isShort(static_cast<size_t>(prior));
            if (newShort != priorShort ? priorShort : rest <= nextWant[k]) {
                return;
            }
        }
        nextWant[k] = rest;
        nextHigh[k] = high ? 1U : 0U;
        nextFor[k] = static_cast<int>(requester);
    };

    // A relay moves room one zone along per round, so a long stack needs a
    // round per zone each way. The no-progress stop below ends most inputs
    // much sooner.
    const int maxRounds = std::max(10, 2 * static_cast<int>(std::min<size_t>(n, 4096)) + 2);
    for (int round = 0; round < maxRounds; ++round) {
        bool anyStolen = false;
        std::fill(nextWant.begin(), nextWant.end(), 0);
        std::fill(nextHigh.begin(), nextHigh.end(), uint8_t{0});
        std::fill(nextFor.begin(), nextFor.end(), -1);
        chainsStale = true;

        for (size_t i = 0; i < n; ++i) {
            // A zone short of its own minimum takes room from either side. A
            // zone at or past it takes only the relayed room, and only from
            // the side the request goes on, so the room moves one way.
            const int ownDeficit = std::max(0, getMinDim(i) - getDim(i));
            const bool relayOnly = ownDeficit <= 0;
            int deficit = ownDeficit;
            if (relayOnly) {
                deficit = relayWant[i];
                if (deficit > 0 && relayFor[i] >= 0) {
                    // Room the requester no longer needs stays where it is.
                    // The requester's need counts the room this zone and its
                    // own relays hold. The room that this zone's relays hold
                    // still has to pass through it, and the room at it is
                    // already here.
                    if (chainsStale) {
                        computeChains();
                        chainsStale = false;
                    }
                    deficit = std::min(deficit, need[static_cast<size_t>(relayFor[i])] + relayed[i]);
                }
            }
            if (deficit <= 0) {
                continue;
            }

            for (size_t j = 0; j < n && deficit > 0; ++j) {
                if (i == j || !perpendicularOverlap(i, j)) {
                    continue;
                }

                const int surplus = std::max(0, getDim(j) - getMinDim(j));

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
                if (relayOnly && donorOnHighSide != (relayHigh[i] != 0U)) {
                    continue;
                }
                if (surplus < deficit) {
                    // Ask the donor to take the rest from its far side first.
                    askRelay(j, deficit - surplus, donorOnHighSide, i);
                }
                if (surplus <= 0) {
                    continue;
                }

                collectMoved(i, j, donorOnHighSide);
                // Every zone that moves with the donor gives room too. One
                // with less room than the steal caps it. It takes the rest
                // from its far side, as the donor does. Else the short zone
                // waits for it forever.
                const int want = std::min(deficit, surplus);
                for (size_t k = 0; k < n; ++k) {
                    if (moved[k] != kDonorSide || k == j) {
                        continue;
                    }
                    const int room = surplusOf(k);
                    if (room >= want) {
                        continue;
                    }
                    askRelay(k, deficit - room, donorOnHighSide, i);
                }
                const int steal = stealLimit(donorOnHighSide, want);

                if (steal > 0) {
                    applySteal(steal, donorOnHighSide);
                    deficit -= steal;
                    // Room the donor took for a relay and has now given on is
                    // spent: it does not take it again for the same request.
                    relayWant[j] = std::max(0, relayWant[j] - steal);
                    anyStolen = true;
                    chainsStale = true;
                }
            }
        }

        // A round that moved nothing and asks for the same relays as the last
        // one would repeat itself: no layout it can reach is closer.
        if (!anyStolen && nextWant == relayWant && nextHigh == relayHigh && nextFor == relayFor) {
            break;
        }
        relayWant.swap(nextWant);
        relayHigh.swap(nextHigh);
        relayFor.swap(nextFor);
    }
}

constexpr size_t kMaxIntChars = static_cast<size_t>(std::numeric_limits<int>::digits10) + 2U;

inline char* appendLiteral(char* dst, QLatin1String s) noexcept
{
    std::memcpy(dst, s.data(), static_cast<size_t>(s.size()));
    return dst + s.size();
}

inline char* appendJsonIntField(char* dst, bool leadingComma, QLatin1String key, int value) noexcept
{
    if (leadingComma) {
        *dst++ = ',';
    }
    *dst++ = '"';
    dst = appendLiteral(dst, key);
    *dst++ = '"';
    *dst++ = ':';
    const auto [end, ec] = std::to_chars(dst, dst + kMaxIntChars, value);
    Q_ASSERT(ec == std::errc{});
    const size_t written = std::min(static_cast<size_t>(end - dst), kMaxIntChars);
    return dst + written;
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
    constexpr size_t kKeysBytes =
        static_cast<size_t>(JsonKeys::Height.size() + JsonKeys::Width.size() + JsonKeys::X.size() + JsonKeys::Y.size());
    // Braces (2) + 4 * (`"` + `"` + `:`) (12) + 3 commas (3) = 17 delimiter bytes.
    constexpr size_t kMaxEncodedBytes = 17U + kKeysBytes + 4U * kMaxIntChars;
    std::array<char, 96> buf;
    static_assert(kMaxEncodedBytes <= sizeof(buf), "rectToJson stack buffer too small");

    char* p = buf.data();
    *p++ = '{';
    p = appendJsonIntField(p, false, JsonKeys::Height, rect.height());
    p = appendJsonIntField(p, true, JsonKeys::Width, rect.width());
    p = appendJsonIntField(p, true, JsonKeys::X, rect.x());
    p = appendJsonIntField(p, true, JsonKeys::Y, rect.y());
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
