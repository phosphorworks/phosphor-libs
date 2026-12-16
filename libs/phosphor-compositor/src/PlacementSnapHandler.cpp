// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PlacementHelpers_p.h"

#include <PhosphorCompositor/PlacementSnapHandler.h>

#include <PhosphorProtocol/ServiceConstants.h>

#include <QVarLengthArray>
#include <QtMath>

#include <cmath>
#include <optional>
#include <utility>

namespace PhosphorCompositor {

PlacementSnapHandler::PlacementSnapHandler(IHost* host, IPlacementTransport* transport)
    : m_host(host)
    , m_transport(transport)
{
}

bool PlacementSnapHandler::isReady() const
{
    if (!m_host || !m_transport) {
        return false;
    }
    return !m_readyCheck || m_readyCheck();
}

bool PlacementSnapHandler::isVisibleOnOwnOutput(const WindowSnapshot& snap, const QString& activeActivity) const
{
    if (!snap.isValid() || hasState(snap.state, WindowStateFlags::Minimized)) {
        return false;
    }
    const QString currentDesk = m_host->currentDesktop(snap.outputId);
    if (!currentDesk.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllDesktops) && !snap.desktops.isEmpty()
        && !snap.desktops.contains(currentDesk)) {
        return false;
    }
    if (!activeActivity.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllActivities)
        && !snap.activities.isEmpty() && !snap.activities.contains(activeActivity)) {
        return false;
    }
    return true;
}

WindowId PlacementSnapHandler::handleCursorMoved(const QPointF& pos, const QString& screenId)
{
    if (!m_focusFollowsMouse || !m_host || !m_isWindowSnapped) {
        return {};
    }
    if (m_isManagedScreen && m_isManagedScreen(screenId)) {
        return {};
    }
    if (m_host->isShowingDesktop()) {
        return {};
    }

    // Pause FFM while a non-snapped window is active on the cursor's screen.
    const WindowId activeId = m_host->activeWindow();
    std::optional<WindowSnapshot> activeSnap;
    if (activeId.isValid()) {
        activeSnap = m_host->windowSnapshot(activeId);
        if (activeSnap.has_value()) {
            const bool isOverlay = m_isPassthroughOverlay && m_isPassthroughOverlay(*activeSnap);
            if (!isOverlay && activeSnap->screenId == screenId && !m_isWindowSnapped(activeSnap->stableId)) {
                return {};
            }
        }
    }

    const QVector<WindowId> order = m_host->stackingOrder();
    if (order.isEmpty()) {
        return {};
    }
    QString activeActivity;
    bool hasActiveActivity = false;
    QVarLengthArray<std::pair<OutputId, QString>, 4> desktopCache;
    const auto desktopForOutput = [&](OutputId outId) -> const QString& {
        for (const auto& entry : desktopCache) {
            if (entry.first == outId) {
                return entry.second;
            }
        }
        desktopCache.emplace_back(outId, m_host->currentDesktop(outId));
        return desktopCache.back().second;
    };

    // Walk top-down and resolve snapshots lazily so pointer motion stops at the
    // first visible window under the cursor instead of snapshotting every window.
    for (qsizetype i = order.size() - 1; i >= 0; --i) {
        const WindowId id = order.at(i);
        std::optional<WindowSnapshot> fetched;
        const WindowSnapshot* snap = nullptr;
        if (activeId.isValid() && id == activeId) {
            if (activeSnap.has_value()) {
                snap = &(*activeSnap);
            }
        } else {
            fetched = m_host->windowSnapshot(id);
            if (fetched.has_value()) {
                snap = &(*fetched);
            }
        }
        if (!snap || !snap->isValid() || hasState(snap->state, WindowStateFlags::Minimized)
            || !snap->frameGeometry.contains(pos)) {
            continue;
        }
        if (!hasActiveActivity) {
            activeActivity = m_host->currentActivity();
            hasActiveActivity = true;
        }
        if (!detail::matchesDesktopAndActivity(*snap, desktopForOutput(snap->outputId), activeActivity)) {
            continue;
        }
        if (m_isPassthroughOverlay && m_isPassthroughOverlay(*snap)) {
            continue;
        }
        // Occlusion guard: do not look through an unsnapped window under the cursor.
        if (!m_isWindowSnapped(snap->stableId)) {
            return {};
        }
        if (snap->id == activeId) {
            return {};
        }
        m_host->activateWindow(snap->id);
        return snap->id;
    }
    return {};
}

bool PlacementSnapHandler::storePreSnapGeometry(WindowId windowId, const QRectF& preCapturedGeometry, bool overwrite)
{
    if (!windowId.isValid() || !isReady()) {
        return false;
    }
    const auto snap = m_host->windowSnapshot(windowId);
    if (!snap.has_value() || snap->stableId.isEmpty()) {
        return false;
    }
    if (m_isTiledOwned && m_isTiledOwned(snap->stableId)) {
        return false;
    }

    QRectF geom = preCapturedGeometry.isValid() ? preCapturedGeometry : snap->frameGeometry;
    if (m_freeGeometryResolver) {
        geom = m_freeGeometryResolver(*snap, geom);
    }
    if (!std::isfinite(geom.x()) || !std::isfinite(geom.y()) || !std::isfinite(geom.width())
        || !std::isfinite(geom.height())) {
        return false;
    }
    const int x = qRound(geom.x());
    const int y = qRound(geom.y());
    const int w = qRound(geom.width());
    const int h = qRound(geom.height());
    if (w <= 0 || h <= 0) {
        return false;
    }

    m_transport->callFireAndForget(
        &m_replyGuard, PhosphorProtocol::Service::Interface::WindowTracking, QStringLiteral("storePreTileGeometry"),
        {snap->stableId, x, y, w, h, snap->screenId, overwrite}, QStringLiteral("storePreTileGeometry"));
    return true;
}

void PlacementSnapHandler::cancelSnap()
{
    if (!m_transport || (m_readyCheck && !m_readyCheck())) {
        return;
    }
    m_transport->sendOneWay(PhosphorProtocol::Service::Interface::WindowDrag, QStringLiteral("cancelSnap"));
}

void PlacementSnapHandler::onWindowClosed(const QString& stableId)
{
    if (stableId.isEmpty()) {
        return;
    }
    m_desktopArrivalParks.cancel(stableId);
    m_minimizeFloatedWindows.remove(stableId);
}

void PlacementSnapHandler::clear()
{
    m_desktopArrivalParks.clear();
    m_minimizeFloatedWindows.clear();
}

} // namespace PhosphorCompositor
