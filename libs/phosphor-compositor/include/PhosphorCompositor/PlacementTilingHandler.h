// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/DesktopMoveStash.h>
#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorCompositor/PlacementTilingPlan.h>
#include <PhosphorProtocol/AutotileTypes.h>

#include <QHash>
#include <QObject>
#include <QPointF>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>

#include <functional>

namespace PhosphorCompositor {

/**
 * @brief Host-agnostic tiling coordinator over IHost and IPlacementTransport.
 *
 * Centralizes shared tiling-family coordination across out-of-process and
 * in-process compositors:
 * - Managed and scrolling screen sets (exact screen-ID membership; scrolling
 *   intersects managed screens).
 * - Single-owner tiled window membership and untile reconciliation.
 * - Notified-window tracking and open/reannounce/release/close transport funnels.
 * - Fullscreen-hold tracking and batch planning via TilingBatchPlanner.
 * - Cross-output transfer coordination (release old managed screen, reannounce new).
 * - Focus-follows-mouse occlusion walk over IHost::stackingOrder().
 * - Engine focus requests over IHost::raiseWindow() / activateWindow().
 *
 * Host-specific geometry apply (animations, layout transactions, compositor
 * claim ledgers, and scroll-tab painting) remains in each host adapter.
 */
class PHOSPHORCOMPOSITOR_EXPORT PlacementTilingHandler
{
public:
    /// Predicate identifying host passthrough overlay windows that FFM looks through.
    using OverlayPredicate = std::function<bool(const WindowSnapshot&)>;

    /// Optional readiness gate (for example daemon bus availability).
    using ReadyCheck = std::function<bool()>;

    /// Optional custom resolver from canonical window ID to host WindowId.
    using WindowResolver = std::function<WindowId(const QString&)>;

    PlacementTilingHandler(IHost* host, IPlacementTransport* transport);
    ~PlacementTilingHandler() = default;

    PlacementTilingHandler(const PlacementTilingHandler&) = delete;
    PlacementTilingHandler& operator=(const PlacementTilingHandler&) = delete;
    PlacementTilingHandler(PlacementTilingHandler&&) = delete;
    PlacementTilingHandler& operator=(PlacementTilingHandler&&) = delete;

    void setFocusFollowsMouse(bool enabled) noexcept
    {
        m_focusFollowsMouse = enabled;
    }

    [[nodiscard]] bool focusFollowsMouse() const noexcept
    {
        return m_focusFollowsMouse;
    }

    void setPassthroughOverlayPredicate(OverlayPredicate predicate)
    {
        m_isPassthroughOverlay = std::move(predicate);
    }

    void setReadyCheck(ReadyCheck check)
    {
        m_readyCheck = std::move(check);
    }

    void setWindowResolver(WindowResolver resolver)
    {
        m_windowResolver = std::move(resolver);
    }

    // ── Managed & scrolling screen sets ──

    void setManagedScreens(const QStringList& screenIds);
    [[nodiscard]] const QSet<QString>& managedScreens() const noexcept
    {
        return m_managedScreens;
    }
    [[nodiscard]] bool isManagedScreen(const QString& screenId) const;

    void setScrollingScreens(const QStringList& screenIds);
    [[nodiscard]] const QSet<QString>& scrollingScreens() const noexcept
    {
        return m_scrollingScreens;
    }
    [[nodiscard]] bool isScrollingScreen(const QString& screenId) const;

    // ── Tiled membership (single owner across screens) ──

    void markWindowTiled(const QString& screenId, const QString& canonicalId);
    bool clearWindowTiledOnScreen(const QString& screenId, const QString& canonicalId);
    bool clearWindowTiledAllScreens(const QString& canonicalId);
    [[nodiscard]] bool isWindowTiled(const QString& canonicalId) const;
    [[nodiscard]] QString tiledScreenForWindow(const QString& canonicalId) const;
    [[nodiscard]] QSet<QString> tiledWindowsOnScreen(const QString& screenId) const;

    // ── Fullscreen holds ──

    void setFullscreenHold(const QString& canonicalId, bool held);
    [[nodiscard]] bool isFullscreenHeld(const QString& canonicalId) const;
    [[nodiscard]] const QSet<QString>& fullscreenHoldWindows() const noexcept
    {
        return m_fullscreenHoldWindows;
    }

    // ── Notified window tracking & transport funnels ──

    [[nodiscard]] bool isWindowNotified(const QString& canonicalId) const
    {
        return m_notifiedWindowScreens.contains(canonicalId);
    }
    [[nodiscard]] QString notifiedScreenForWindow(const QString& canonicalId) const
    {
        return m_notifiedWindowScreens.value(canonicalId);
    }

    /// Announce a window to the tiling engine via Tiling.windowOpened (focusEligible=true)
    /// or Tiling.windowReannounced (focusEligible=false) when @p screenId is managed.
    bool notifyWindowOpened(const QString& canonicalId, const QString& screenId, const QSize& minSize = {},
                            bool focusEligible = true);

    /// Drop local tracking for @p canonicalId and notify Tiling.releaseWindowTracking
    /// when @p screenId (or its last notified screen) is managed.
    void releaseWindowTracking(const QString& canonicalId, const QString& screenId = {});

    /// Drop all local tracking for @p canonicalId and notify Tiling.windowClosed
    /// when @p screenId (or its last notified screen) is managed.
    void notifyWindowClosed(const QString& canonicalId, const QString& screenId = {});

    /// Drop local tracking for @p canonicalId without issuing transport calls.
    void cleanupWindow(const QString& canonicalId);

    // ── Batch planning & untile reconciliation ──

    /// Plan a windowsTileRequested batch through TilingBatchPlanner, injecting
    /// current fullscreen holds and any host-supplied window resolver.
    [[nodiscard]] TilingBatchPlan planTileBatch(const PhosphorProtocol::TileRequestList& requests,
                                                const TilingBatchPlanOptions& options = {}) const;

    /// Update tracked tiled membership to match the non-floating tiles in @p plan,
    /// returning per-screen lists of previously tiled windows dropped by @p plan.
    QHash<QString, QStringList> commitPlannedMembership(const TilingBatchPlan& plan);

    /// Remove @p windowIds from @p screenId's tracked tiled set (for Tiling.windowsUntiledOnScreen).
    /// Returns the IDs that were actually tracked on @p screenId.
    QStringList applyUntiledWindows(const QString& screenId, const QStringList& windowIds);

    // ── Cross-output transfer ──

    /// Handle a window crossing from @p prevScreenId to @p newScreenId.
    /// When @p eligibleForTiling is true and @p newScreenId is managed, releases
    /// old managed tracking (if @p prevScreenId was managed) and reannounces on
    /// @p newScreenId with focusEligible=false. Returns true when reannounced.
    bool handleWindowScreenCrossing(const QString& canonicalId, const QString& prevScreenId, const QString& newScreenId,
                                    const QSize& minSize = {}, bool eligibleForTiling = true);

    // ── Focus-follows-mouse & engine focus requests ──

    /// Activate the topmost tiled window under @p pos on a managed screen when
    /// focus-follows-mouse is enabled, honoring occlusion by floating/dialog windows.
    WindowId handleCursorMoved(const QPointF& pos, const QString& screenId);

    /// Raise and activate @p canonicalId when live and visible on its active desktop/activity.
    WindowId handleFocusWindowRequested(const QString& canonicalId);

    // ── Desktop-move stash ──

    [[nodiscard]] DesktopMoveStash& desktopMoveStash() noexcept
    {
        return m_desktopMoveStash;
    }

    [[nodiscard]] const DesktopMoveStash& desktopMoveStash() const noexcept
    {
        return m_desktopMoveStash;
    }

    /// Clear all managed screens, tiled membership, notified state, holds, and stash.
    void clear();

private:
    [[nodiscard]] bool isReady() const;
    [[nodiscard]] bool isVisibleOnOwnOutput(const WindowSnapshot& snap, const QString& activeActivity) const;
    [[nodiscard]] bool isSnapshotTiled(const WindowSnapshot& snap) const;
    [[nodiscard]] OutputId outputIdForScreen(const QString& screenId) const;
    [[nodiscard]] WindowId resolveWindow(const QString& canonicalId) const;

    IHost* m_host = nullptr;
    IPlacementTransport* m_transport = nullptr;
    bool m_focusFollowsMouse = false;
    OverlayPredicate m_isPassthroughOverlay;
    ReadyCheck m_readyCheck;
    WindowResolver m_windowResolver;

    QSet<QString> m_managedScreens;
    QSet<QString> m_scrollingScreens;
    QHash<QString, QSet<QString>> m_tiledByScreen;
    QHash<QString, QString> m_tiledScreenByWindow;
    QHash<QString, QSet<QString>> m_tiledCanonicalBySuffix;
    QHash<QString, QString> m_notifiedWindowScreens;
    QSet<QString> m_fullscreenHoldWindows;
    DesktopMoveStash m_desktopMoveStash;
    QObject m_replyGuard;
};

} // namespace PhosphorCompositor
