// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/DesktopArrivalParks.h>
#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>

#include <QObject>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>

#include <functional>

namespace PhosphorCompositor {

/**
 * @brief Host-agnostic snap-mode helper over IHost and IPlacementTransport.
 *
 * Centralizes shared snap-mode behaviors that work identically across
 * out-of-process and in-process compositors:
 * - Focus-follows-mouse occlusion walk over IHost::stackingOrder().
 * - Pre-tile / pre-snap geometry persistence via WindowTracking.storePreTileGeometry.
 * - Drag snap cancellation via WindowDrag.cancelSnap.
 * - Desktop-arrival park tracking via DesktopArrivalParks.
 * - Minimize-float ownership tracking keyed by stable window ID.
 *
 * D-Bus-specific latency caches (instant restore cache) and retry budgets stay
 * in the D-Bus host adapter.
 */
class PHOSPHORCOMPOSITOR_EXPORT PlacementSnapHandler
{
public:
    /// Predicate reporting whether a screen is managed by autotiling or scrolling.
    using ScreenPredicate = std::function<bool(const QString& screenId)>;

    /// Predicate reporting whether a window (by stableId) is currently snapped.
    using WindowPredicate = std::function<bool(const QString& stableId)>;

    /// Predicate identifying host passthrough overlay windows that FFM looks through.
    using OverlayPredicate = std::function<bool(const WindowSnapshot&)>;

    /// Optional free-geometry normalizer (for example substituting pre-maximize restore geometry).
    using FreeGeometryResolver = std::function<QRectF(const WindowSnapshot&, const QRectF& rawGeom)>;

    /// Optional readiness gate (for example D-Bus daemon availability).
    using ReadyCheck = std::function<bool()>;

    PlacementSnapHandler(IHost* host, IPlacementTransport* transport);
    ~PlacementSnapHandler() = default;

    PlacementSnapHandler(const PlacementSnapHandler&) = delete;
    PlacementSnapHandler& operator=(const PlacementSnapHandler&) = delete;
    PlacementSnapHandler(PlacementSnapHandler&&) = delete;
    PlacementSnapHandler& operator=(PlacementSnapHandler&&) = delete;

    void setFocusFollowsMouse(bool enabled) noexcept
    {
        m_focusFollowsMouse = enabled;
    }

    [[nodiscard]] bool focusFollowsMouse() const noexcept
    {
        return m_focusFollowsMouse;
    }

    void setManagedScreenPredicate(ScreenPredicate predicate)
    {
        m_isManagedScreen = std::move(predicate);
    }

    void setSnappedWindowPredicate(WindowPredicate predicate)
    {
        m_isWindowSnapped = std::move(predicate);
    }

    void setTiledOwnedPredicate(WindowPredicate predicate)
    {
        m_isTiledOwned = std::move(predicate);
    }

    void setPassthroughOverlayPredicate(OverlayPredicate predicate)
    {
        m_isPassthroughOverlay = std::move(predicate);
    }

    void setFreeGeometryResolver(FreeGeometryResolver resolver)
    {
        m_freeGeometryResolver = std::move(resolver);
    }

    void setReadyCheck(ReadyCheck check)
    {
        m_readyCheck = std::move(check);
    }

    /// Activate the topmost snapped window under @p pos when focus-follows-mouse
    /// is enabled, preserving the occlusion guard for floating/dialog windows.
    /// Returns the activated WindowId, or an invalid WindowId when no activation occurs.
    WindowId handleCursorMoved(const QPointF& pos, const QString& screenId);

    /// Persist a window's pre-snap geometry through WindowTracking.storePreTileGeometry.
    /// Skips windows owned by autotile/scrolling or with non-positive geometry.
    /// Returns true when the transport call was issued.
    bool storePreSnapGeometry(WindowId windowId, const QRectF& preCapturedGeometry = {}, bool overwrite = false);

    /// Send WindowDrag.cancelSnap as a one-way notification.
    void cancelSnap();

    // ── Desktop-arrival parks ──

    [[nodiscard]] DesktopArrivalParks& desktopArrivalParks() noexcept
    {
        return m_desktopArrivalParks;
    }

    [[nodiscard]] const DesktopArrivalParks& desktopArrivalParks() const noexcept
    {
        return m_desktopArrivalParks;
    }

    // ── Minimize-float ownership tracking ──

    [[nodiscard]] bool isMinimizeFloated(const QString& stableId) const
    {
        return m_minimizeFloatedWindows.contains(stableId);
    }

    void adoptMinimizeFloated(const QString& stableId)
    {
        if (!stableId.isEmpty()) {
            m_minimizeFloatedWindows.insert(stableId);
        }
    }

    bool removeMinimizeFloated(const QString& stableId)
    {
        return m_minimizeFloatedWindows.remove(stableId);
    }

    /// Clean up per-window bookkeeping when a window closes.
    void onWindowClosed(const QString& stableId);

    /// Clear all local snap bookkeeping on teardown or daemon loss.
    void clear();

private:
    [[nodiscard]] bool isReady() const;
    [[nodiscard]] bool isVisibleOnOwnOutput(const WindowSnapshot& snap, const QString& activeActivity) const;

    IHost* m_host = nullptr;
    IPlacementTransport* m_transport = nullptr;
    bool m_focusFollowsMouse = false;

    ScreenPredicate m_isManagedScreen;
    WindowPredicate m_isWindowSnapped;
    WindowPredicate m_isTiledOwned;
    OverlayPredicate m_isPassthroughOverlay;
    FreeGeometryResolver m_freeGeometryResolver;
    ReadyCheck m_readyCheck;

    DesktopArrivalParks m_desktopArrivalParks;
    QSet<QString> m_minimizeFloatedWindows;
    QObject m_replyGuard;
};

} // namespace PhosphorCompositor
