// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PlacementHelpers_p.h"

#include <PhosphorCompositor/PlacementTilingPlan.h>

#include <QHash>
#include <QStringView>

namespace PhosphorCompositor {

namespace {

struct ResolvedWindow
{
    WindowId id;
    const WindowSnapshot* snap = nullptr;
};

} // namespace

TilingBatchPlan TilingBatchPlanner::planBatch(const IHost* host, const PhosphorProtocol::TileRequestList& requests,
                                              const TilingBatchPlanOptions& options)
{
    TilingBatchPlan plan;
    if (!host || requests.isEmpty()) {
        return plan;
    }

    // Build suffix lookup lazily only when exact host lookup misses.
    // Keep snapshots alive for the duration of planBatch so QStringView keys
    // and WindowSnapshot pointers stay valid with zero suffix allocations.
    QVector<WindowSnapshot> suffixSnaps;
    QHash<QStringView, ResolvedWindow> bySuffix;
    bool suffixIndexBuilt = false;
    const auto ensureSuffixIndex = [&]() {
        if (suffixIndexBuilt) {
            return;
        }
        suffixIndexBuilt = true;
        const QVector<WindowId> order = host->stackingOrder();
        host->fillWindowSnapshots(order, suffixSnaps);
        bySuffix.reserve(suffixSnaps.size());
        for (const WindowSnapshot& snap : std::as_const(suffixSnaps)) {
            if (snap.stableId.isEmpty()) {
                continue;
            }
            bySuffix.insert(detail::extractWindowSuffixView(snap.stableId), ResolvedWindow{snap.id, &snap});
        }
    };

    const auto resolveWindow = [&](const QString& canonicalId) -> ResolvedWindow {
        if (canonicalId.isEmpty()) {
            return {};
        }
        if (options.windowResolver) {
            return ResolvedWindow{options.windowResolver(canonicalId), nullptr};
        }
        const WindowId id = host->findWindowByStableId(canonicalId);
        if (id.isValid()) {
            return ResolvedWindow{id, nullptr};
        }
        ensureSuffixIndex();
        return bySuffix.value(detail::extractWindowSuffixView(canonicalId));
    };

    plan.tiles.reserve(requests.size());
    for (const PhosphorProtocol::TileRequestEntry& req : requests) {
        if (!req.validationError().isEmpty() || req.windowId.isEmpty()) {
            ++plan.skippedInvalidCount;
            continue;
        }

        if (!req.screenId.isEmpty()) {
            plan.touchedScreens.insert(req.screenId);
        }

        const ResolvedWindow resolved = resolveWindow(req.windowId);

        if (req.floating) {
            PlannedFloatEntry floatEntry;
            floatEntry.windowId = resolved.id;
            floatEntry.canonicalId = req.windowId;
            if (resolved.snap && resolved.snap->isValid()) {
                floatEntry.liveStableId = resolved.snap->stableId;
            } else if (resolved.id.isValid()) {
                if (const auto snap = host->windowSnapshot(resolved.id); snap.has_value() && snap->isValid()) {
                    floatEntry.liveStableId = snap->stableId;
                }
            }
            floatEntry.screenId = req.screenId;
            plan.floats.push_back(std::move(floatEntry));
            continue;
        }

        if (req.width <= 0 || req.height <= 0) {
            ++plan.skippedInvalidCount;
            continue;
        }

        if (!resolved.id.isValid()) {
            ++plan.skippedUnresolvedCount;
            continue;
        }

        std::optional<WindowSnapshot> fetchedSnap;
        const WindowSnapshot* snap = resolved.snap;
        if (!snap) {
            fetchedSnap = host->windowSnapshot(resolved.id);
            if (fetchedSnap.has_value()) {
                snap = &(*fetchedSnap);
            }
        }
        if (!snap || !snap->isValid()) {
            ++plan.skippedUnresolvedCount;
            continue;
        }

        // Record every valid non-floating batch member before live-state apply
        // skips so untile reconciliation never drops a still-tiled window that
        // was skipped mid-drag, minimized, or held fullscreen.
        if (!req.screenId.isEmpty()) {
            plan.tiledByScreen[req.screenId].insert(req.windowId);
            if (req.viewImmediate) {
                plan.immediateViewScreens.insert(req.screenId);
            }
        }

        if (options.skipMinimized && hasState(snap->state, WindowStateFlags::Minimized)) {
            ++plan.skippedMinimizedCount;
            continue;
        }

        if (options.skipInteractiveGesture
            && hasAnyState(snap->state, WindowStateFlags::InteractiveMove | WindowStateFlags::InteractiveResize)) {
            ++plan.skippedGestureCount;
            continue;
        }

        if (options.skipFullscreen) {
            const bool isFs =
                hasAnyState(snap->state, WindowStateFlags::Fullscreen | WindowStateFlags::RequestedFullscreen);
            const bool isHeld = options.fullscreenHoldWindows.contains(req.windowId)
                || (!snap->stableId.isEmpty() && options.fullscreenHoldWindows.contains(snap->stableId));
            if (isFs && (!req.windowedFullscreen || isHeld)) {
                ++plan.skippedFullscreenCount;
                continue;
            }
        }

        PlannedTileEntry tile;
        tile.windowId = resolved.id;
        tile.targetRect = QRect(req.x, req.y, req.width, req.height);
        tile.visualPos = QPoint(req.visualX, req.visualY);
        tile.viewDelta = req.viewDelta;
        tile.monocle = req.monocle;
        tile.windowedFullscreen = req.windowedFullscreen;
        tile.maximizedToEdges = req.maximizedToEdges;
        tile.hasVisualPos = req.hasVisualPos;
        tile.viewImmediate = req.viewImmediate;
        tile.canonicalId = req.windowId;
        tile.liveStableId = snap->stableId;
        tile.screenId = req.screenId;
        tile.stacking = req.stacking;
        tile.scrollEdge = req.scrollEdge;
        tile.tabFrom = req.tabFrom;

        plan.tiles.push_back(std::move(tile));
    }

    return plan;
}

} // namespace PhosphorCompositor
