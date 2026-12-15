// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/PlacementTilingPlan.h>

#include <QHash>

namespace PhosphorCompositor {

namespace {

[[nodiscard]] QString extractPlanWindowSuffix(const QString& id)
{
    const qsizetype pipe = id.lastIndexOf(QLatin1Char('|'));
    if (pipe >= 0 && pipe + 1 < id.size()) {
        return id.mid(pipe + 1);
    }
    return id;
}

} // namespace

TilingBatchPlan TilingBatchPlanner::planBatch(const IHost* host, const PhosphorProtocol::TileRequestList& requests,
                                              const TilingBatchPlanOptions& options)
{
    TilingBatchPlan plan;
    if (!host || requests.isEmpty()) {
        return plan;
    }

    // Build suffix lookup lazily only when exact host lookup misses.
    QHash<QString, WindowId> bySuffix;
    bool suffixIndexBuilt = false;
    const auto ensureSuffixIndex = [&]() {
        if (suffixIndexBuilt) {
            return;
        }
        suffixIndexBuilt = true;
        const QVector<WindowId> order = host->stackingOrder();
        QVector<WindowSnapshot> snaps;
        host->fillWindowSnapshots(order, snaps);
        bySuffix.reserve(snaps.size());
        for (const WindowSnapshot& snap : std::as_const(snaps)) {
            if (snap.stableId.isEmpty()) {
                continue;
            }
            bySuffix.insert(extractPlanWindowSuffix(snap.stableId), snap.id);
        }
    };

    const auto resolveWindow = [&](const QString& canonicalId) -> WindowId {
        if (canonicalId.isEmpty()) {
            return {};
        }
        if (options.windowResolver) {
            return options.windowResolver(canonicalId);
        }
        WindowId id = host->findWindowByStableId(canonicalId);
        if (id.isValid()) {
            return id;
        }
        ensureSuffixIndex();
        return bySuffix.value(extractPlanWindowSuffix(canonicalId));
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

        const WindowId resolved = resolveWindow(req.windowId);

        if (req.floating) {
            PlannedFloatEntry floatEntry;
            floatEntry.windowId = resolved;
            floatEntry.canonicalId = req.windowId;
            if (resolved.isValid()) {
                if (const auto snap = host->windowSnapshot(resolved); snap.has_value() && snap->isValid()) {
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

        if (!resolved.isValid()) {
            ++plan.skippedUnresolvedCount;
            continue;
        }

        const std::optional<WindowSnapshot> snap = host->windowSnapshot(resolved);
        if (!snap.has_value() || !snap->isValid()) {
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
        tile.windowId = resolved;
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
