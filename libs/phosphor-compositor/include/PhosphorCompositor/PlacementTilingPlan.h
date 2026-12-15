// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorProtocol/AutotileTypes.h>

#include <QHash>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>

namespace PhosphorCompositor {

/**
 * @brief Planned non-floating tile placement produced by TilingBatchPlanner.
 *
 * Carries the resolved host WindowId, target geometry, and tiling metadata.
 * Separating planning from host-specific apply lets out-of-process and
 * in-process compositors share one validation and gating pipeline.
 */
struct PlannedTileEntry
{
    WindowId windowId;
    QRect targetRect;
    QPoint visualPos;
    int viewDelta = 0;
    bool monocle = false;
    bool windowedFullscreen = false;
    bool maximizedToEdges = false;
    bool hasVisualPos = false;
    bool viewImmediate = false;

    QString canonicalId;
    QString liveStableId;
    QString screenId;
    QString stacking;
    QString scrollEdge;
    QString tabFrom;
};

/**
 * @brief Planned floating cleanup entry produced by TilingBatchPlanner.
 */
struct PlannedFloatEntry
{
    WindowId windowId;
    QString canonicalId;
    QString liveStableId;
    QString screenId;
};

/**
 * @brief Host-agnostic output of planning one windowsTileRequested batch.
 */
struct TilingBatchPlan
{
    QVector<PlannedTileEntry> tiles;
    QVector<PlannedFloatEntry> floats;
    QHash<QString, QSet<QString>> tiledByScreen;
    QSet<QString> immediateViewScreens;
    QSet<QString> touchedScreens;
    int skippedInvalidCount = 0;
    int skippedUnresolvedCount = 0;
    int skippedFullscreenCount = 0;
    int skippedGestureCount = 0;
    int skippedMinimizedCount = 0;
};

/**
 * @brief Options controlling how TilingBatchPlanner filters a tile batch.
 */
struct TilingBatchPlanOptions
{
    /// Canonical window IDs currently held out of tiling for genuine fullscreen.
    QSet<QString> fullscreenHoldWindows;

    /// Skip entries whose live snapshot has Minimized set.
    bool skipMinimized = true;

    /// Skip entries whose live snapshot has InteractiveMove or InteractiveResize set.
    bool skipInteractiveGesture = true;

    /// Skip entries whose live snapshot is fullscreen unless windowedFullscreen is requested and not held.
    bool skipFullscreen = true;

    /// Optional resolver mapping canonical window IDs to live host WindowIds.
    /// Defaults to IHost::findWindowByStableId with composite suffix fallback.
    std::function<WindowId(const QString&)> windowResolver;
};

/**
 * @brief Splits a windowsTileRequested batch into a shared plan and a host apply phase.
 *
 * Validates protocol entries, resolves live host windows, partitions floating
 * entries from tile entries, enforces fullscreen/gesture/minimized gates, and
 * computes per-screen active tile sets for untile reconciliation.
 */
class PHOSPHORCOMPOSITOR_EXPORT TilingBatchPlanner
{
public:
    [[nodiscard]] static TilingBatchPlan planBatch(const IHost* host, const PhosphorProtocol::TileRequestList& requests,
                                                   const TilingBatchPlanOptions& options = {});
};

} // namespace PhosphorCompositor
