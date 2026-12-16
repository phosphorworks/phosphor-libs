// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PlacementHelpers_p.h"

#include <PhosphorCompositor/PlacementTilingHandler.h>
#include <PhosphorCompositor/UntileDecisions.h>

#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorProtocol/ServiceConstants.h>

#include <QStringView>
#include <QVarLengthArray>

#include <algorithm>
#include <utility>
#include <optional>

namespace PhosphorCompositor {

PlacementTilingHandler::PlacementTilingHandler(IHost* host, IPlacementTransport* transport)
    : m_host(host)
    , m_transport(transport)
{
}

bool PlacementTilingHandler::isReady() const
{
    if (!m_host || !m_transport) {
        return false;
    }
    return !m_readyCheck || m_readyCheck();
}

void PlacementTilingHandler::setManagedScreens(const QStringList& screenIds)
{
    m_managedScreens.clear();
    m_managedScreens.reserve(screenIds.size());
    for (const QString& id : screenIds) {
        if (!id.isEmpty()) {
            m_managedScreens.insert(id);
        }
    }
}

bool PlacementTilingHandler::isManagedScreen(const QString& screenId) const
{
    return !screenId.isEmpty() && m_managedScreens.contains(screenId);
}

void PlacementTilingHandler::setScrollingScreens(const QStringList& screenIds)
{
    m_scrollingScreens.clear();
    m_scrollingScreens.reserve(screenIds.size());
    for (const QString& id : screenIds) {
        if (!id.isEmpty()) {
            m_scrollingScreens.insert(id);
        }
    }
}

bool PlacementTilingHandler::isScrollingScreen(const QString& screenId) const
{
    return !screenId.isEmpty() && m_scrollingScreens.contains(screenId) && isManagedScreen(screenId);
}

void PlacementTilingHandler::markWindowTiled(const QString& screenId, const QString& canonicalId)
{
    if (screenId.isEmpty() || canonicalId.isEmpty()) {
        return;
    }
    const auto prevIt = m_tiledScreenByWindow.find(canonicalId);
    if (prevIt != m_tiledScreenByWindow.end()) {
        if (prevIt.value() == screenId) {
            return;
        }
        auto oldScreenIt = m_tiledByScreen.find(prevIt.value());
        if (oldScreenIt != m_tiledByScreen.end()) {
            oldScreenIt.value().remove(canonicalId);
            if (oldScreenIt.value().isEmpty()) {
                m_tiledByScreen.erase(oldScreenIt);
            }
        }
        prevIt.value() = screenId;
        m_tiledByScreen[screenId].insert(canonicalId);
        return;
    }
    m_tiledScreenByWindow.insert(canonicalId, screenId);
    m_tiledByScreen[screenId].insert(canonicalId);
    const QStringView suffixView = detail::extractWindowSuffixView(canonicalId);
    if (auto sufIt = m_tiledCanonicalBySuffix.find(detail::nonOwningString(suffixView));
        sufIt != m_tiledCanonicalBySuffix.end()) {
        sufIt.value().insert(canonicalId);
    } else {
        m_tiledCanonicalBySuffix[suffixView.toString()].insert(canonicalId);
    }
}

bool PlacementTilingHandler::clearWindowTiledOnScreen(const QString& screenId, const QString& canonicalId)
{
    if (screenId.isEmpty() || canonicalId.isEmpty()) {
        return false;
    }
    auto screenIt = m_tiledByScreen.find(screenId);
    if (screenIt == m_tiledByScreen.end() || !screenIt.value().remove(canonicalId)) {
        return false;
    }
    if (screenIt.value().isEmpty()) {
        m_tiledByScreen.erase(screenIt);
    }
    const auto winIt = m_tiledScreenByWindow.find(canonicalId);
    if (winIt != m_tiledScreenByWindow.end() && winIt.value() == screenId) {
        m_tiledScreenByWindow.erase(winIt);
        const QStringView suffixView = detail::extractWindowSuffixView(canonicalId);
        if (auto sufIt = m_tiledCanonicalBySuffix.find(detail::nonOwningString(suffixView));
            sufIt != m_tiledCanonicalBySuffix.end()) {
            sufIt.value().remove(canonicalId);
            if (sufIt.value().isEmpty()) {
                m_tiledCanonicalBySuffix.erase(sufIt);
            }
        }
    }
    return true;
}

bool PlacementTilingHandler::clearWindowTiledAllScreens(const QString& canonicalId)
{
    if (canonicalId.isEmpty()) {
        return false;
    }
    const auto winIt = m_tiledScreenByWindow.find(canonicalId);
    if (winIt == m_tiledScreenByWindow.end()) {
        return false;
    }
    const QString screenId = winIt.value();
    m_tiledScreenByWindow.erase(winIt);
    const QStringView suffixView = detail::extractWindowSuffixView(canonicalId);
    if (auto sufIt = m_tiledCanonicalBySuffix.find(detail::nonOwningString(suffixView));
        sufIt != m_tiledCanonicalBySuffix.end()) {
        sufIt.value().remove(canonicalId);
        if (sufIt.value().isEmpty()) {
            m_tiledCanonicalBySuffix.erase(sufIt);
        }
    }
    auto screenIt = m_tiledByScreen.find(screenId);
    if (screenIt != m_tiledByScreen.end()) {
        screenIt.value().remove(canonicalId);
        if (screenIt.value().isEmpty()) {
            m_tiledByScreen.erase(screenIt);
        }
    }
    return true;
}

bool PlacementTilingHandler::isWindowTiled(const QString& canonicalId) const
{
    return !canonicalId.isEmpty() && m_tiledScreenByWindow.contains(canonicalId);
}

bool PlacementTilingHandler::isSnapshotTiled(const WindowSnapshot& snap) const
{
    if (snap.stableId.isEmpty()) {
        return false;
    }
    if (m_tiledScreenByWindow.contains(snap.stableId)) {
        return true;
    }
    const QStringView suffixView = detail::extractWindowSuffixView(snap.stableId);
    const auto sufIt = m_tiledCanonicalBySuffix.constFind(detail::nonOwningString(suffixView));
    return sufIt != m_tiledCanonicalBySuffix.constEnd() && !sufIt.value().isEmpty();
}

QString PlacementTilingHandler::tiledScreenForWindow(const QString& canonicalId) const
{
    return canonicalId.isEmpty() ? QString() : m_tiledScreenByWindow.value(canonicalId);
}

QSet<QString> PlacementTilingHandler::tiledWindowsOnScreen(const QString& screenId) const
{
    return screenId.isEmpty() ? QSet<QString>{} : m_tiledByScreen.value(screenId);
}

void PlacementTilingHandler::setFullscreenHold(const QString& canonicalId, bool held)
{
    if (canonicalId.isEmpty()) {
        return;
    }
    if (held) {
        m_fullscreenHoldWindows.insert(canonicalId);
    } else {
        m_fullscreenHoldWindows.remove(canonicalId);
    }
}

bool PlacementTilingHandler::isFullscreenHeld(const QString& canonicalId) const
{
    return !canonicalId.isEmpty() && m_fullscreenHoldWindows.contains(canonicalId);
}

bool PlacementTilingHandler::notifyWindowOpened(const QString& canonicalId, const QString& screenId,
                                                const QSize& minSize, bool focusEligible)
{
    if (canonicalId.isEmpty() || screenId.isEmpty() || !isManagedScreen(screenId) || !isReady()) {
        return false;
    }
    m_notifiedWindowScreens.insert(canonicalId, screenId);
    const QString method = focusEligible ? QStringLiteral("windowOpened") : QStringLiteral("windowReannounced");
    const int minW = std::max(0, minSize.width());
    const int minH = std::max(0, minSize.height());
    m_transport->callFireAndForget(&m_replyGuard, PhosphorProtocol::Service::Interface::Tiling, method,
                                   {canonicalId, screenId, minW, minH}, method);
    return true;
}

void PlacementTilingHandler::releaseWindowTracking(const QString& canonicalId, const QString& screenId)
{
    if (canonicalId.isEmpty()) {
        return;
    }
    const QString effectiveScreen = screenId.isEmpty() ? m_notifiedWindowScreens.value(canonicalId) : screenId;
    cleanupWindow(canonicalId);
    if (!isReady()) {
        return;
    }
    if (!effectiveScreen.isEmpty() && isManagedScreen(effectiveScreen)) {
        m_transport->callFireAndForget(&m_replyGuard, PhosphorProtocol::Service::Interface::Tiling,
                                       QStringLiteral("releaseWindowTracking"), {canonicalId},
                                       QStringLiteral("releaseWindowTracking"));
    }
}

void PlacementTilingHandler::notifyWindowClosed(const QString& canonicalId, const QString& screenId)
{
    if (canonicalId.isEmpty()) {
        return;
    }
    const QString effectiveScreen = screenId.isEmpty() ? m_notifiedWindowScreens.value(canonicalId) : screenId;
    cleanupWindow(canonicalId);
    m_desktopMoveStash.forget(canonicalId);
    if (!isReady()) {
        return;
    }
    if (!effectiveScreen.isEmpty() && isManagedScreen(effectiveScreen)) {
        m_transport->callFireAndForget(&m_replyGuard, PhosphorProtocol::Service::Interface::Tiling,
                                       QStringLiteral("windowClosed"), {canonicalId}, QStringLiteral("windowClosed"));
    }
}

void PlacementTilingHandler::cleanupWindow(const QString& canonicalId)
{
    if (canonicalId.isEmpty()) {
        return;
    }
    clearWindowTiledAllScreens(canonicalId);
    m_notifiedWindowScreens.remove(canonicalId);
    m_fullscreenHoldWindows.remove(canonicalId);
}

TilingBatchPlan PlacementTilingHandler::planTileBatch(const PhosphorProtocol::TileRequestList& requests,
                                                      const TilingBatchPlanOptions& options) const
{
    if (m_fullscreenHoldWindows.isEmpty() && (options.windowResolver || !m_windowResolver)) {
        return TilingBatchPlanner::planBatch(m_host, requests, options);
    }
    TilingBatchPlanOptions merged = options;
    if (merged.fullscreenHoldWindows.isEmpty() && !m_fullscreenHoldWindows.isEmpty()) {
        merged.fullscreenHoldWindows = m_fullscreenHoldWindows;
    } else if (!m_fullscreenHoldWindows.isEmpty()) {
        merged.fullscreenHoldWindows.unite(m_fullscreenHoldWindows);
    }
    if (!merged.windowResolver && m_windowResolver) {
        merged.windowResolver = m_windowResolver;
    }
    return TilingBatchPlanner::planBatch(m_host, requests, merged);
}

OutputId PlacementTilingHandler::outputIdForScreen(const QString& screenId) const
{
    if (!m_host || screenId.isEmpty()) {
        return {};
    }
    const QVector<OutputSnapshot> outs = m_host->outputs();
    for (const OutputSnapshot& out : outs) {
        if (out.screenId == screenId || ::PhosphorIdentity::VirtualScreenId::samePhysical(out.screenId, screenId)) {
            return out.id;
        }
    }
    return {};
}

QHash<QString, QStringList> PlacementTilingHandler::commitPlannedMembership(const TilingBatchPlan& plan)
{
    for (const PlannedFloatEntry& fl : plan.floats) {
        if (!fl.canonicalId.isEmpty()) {
            clearWindowTiledAllScreens(fl.canonicalId);
        }
        if (!fl.liveStableId.isEmpty() && fl.liveStableId != fl.canonicalId) {
            clearWindowTiledAllScreens(fl.liveStableId);
        }
    }

    for (auto it = plan.tiledByScreen.constBegin(); it != plan.tiledByScreen.constEnd(); ++it) {
        const QString& screenId = it.key();
        for (const QString& canonicalId : it.value()) {
            if (!screenId.isEmpty() && !canonicalId.isEmpty()) {
                markWindowTiled(screenId, canonicalId);
                m_notifiedWindowScreens.insert(canonicalId, screenId);
            }
        }
    }

    QString activeActivity;
    bool hasActiveActivity = false;
    QHash<QString, QStringList> untiledByScreen;
    QVarLengthArray<QString, 16> dropped;
    for (auto it = plan.tiledByScreen.constBegin(); it != plan.tiledByScreen.constEnd(); ++it) {
        const QString& screenId = it.key();
        if (plan.immediateViewScreens.contains(screenId)) {
            continue;
        }
        const auto curIt = m_tiledByScreen.constFind(screenId);
        if (curIt == m_tiledByScreen.constEnd()) {
            continue;
        }
        dropped.clear();
        for (const QString& wid : curIt.value()) {
            if (!it.value().contains(wid)) {
                dropped.append(wid);
            }
        }
        if (dropped.isEmpty()) {
            continue;
        }
        if (!hasActiveActivity) {
            activeActivity = m_host ? m_host->currentActivity() : QString();
            hasActiveActivity = true;
        }
        const OutputId batchOutId = outputIdForScreen(screenId);
        const QString batchDesk = m_host ? m_host->currentDesktop(batchOutId) : QString();
        QStringList removed;
        removed.reserve(dropped.size());
        for (const QString& wid : std::as_const(dropped)) {
            bool resolved = false;
            bool onBatchDesktop = true;
            bool onCurrentActivity = true;
            bool beingDragged = false;
            if (m_host) {
                const WindowId hostId = resolveWindow(wid);
                if (hostId.isValid()) {
                    if (const auto snap = m_host->windowSnapshot(hostId); snap.has_value() && snap->isValid()) {
                        resolved = true;
                        const QString refDesk =
                            !batchDesk.isEmpty() ? batchDesk : m_host->currentDesktop(snap->outputId);
                        onBatchDesktop = refDesk.isEmpty() || hasState(snap->state, WindowStateFlags::OnAllDesktops)
                            || snap->desktops.isEmpty() || snap->desktops.contains(refDesk);
                        onCurrentActivity = activeActivity.isEmpty()
                            || hasState(snap->state, WindowStateFlags::OnAllActivities) || snap->activities.isEmpty()
                            || snap->activities.contains(activeActivity);
                        beingDragged = hasState(snap->state, WindowStateFlags::InteractiveMove);
                    }
                }
            }
            if (!UntileDecisions::untilesOnBatchScreen(resolved, onBatchDesktop, onCurrentActivity, beingDragged,
                                                       /*expectedOutputMoveFromBatchScreen=*/false)) {
                continue;
            }
            if (clearWindowTiledOnScreen(screenId, wid)) {
                removed.push_back(wid);
            }
        }
        if (!removed.isEmpty()) {
            removed.sort();
            untiledByScreen.insert(screenId, std::move(removed));
        }
    }
    return untiledByScreen;
}

QStringList PlacementTilingHandler::applyUntiledWindows(const QString& screenId, const QStringList& windowIds)
{
    QStringList removed;
    if (screenId.isEmpty() || windowIds.isEmpty()) {
        return removed;
    }
    removed.reserve(windowIds.size());
    for (const QString& wid : windowIds) {
        if (clearWindowTiledOnScreen(screenId, wid)) {
            removed.push_back(wid);
        }
    }
    return removed;
}

bool PlacementTilingHandler::handleWindowScreenCrossing(const QString& canonicalId, const QString& prevScreenId,
                                                        const QString& newScreenId, const QSize& minSize,
                                                        bool eligibleForTiling)
{
    if (canonicalId.isEmpty() || prevScreenId.isEmpty() || newScreenId.isEmpty() || prevScreenId == newScreenId) {
        return false;
    }
    const bool prevManaged = isManagedScreen(prevScreenId);
    const bool newManaged = isManagedScreen(newScreenId);
    if (prevManaged) {
        releaseWindowTracking(canonicalId, prevScreenId);
    }
    if (newManaged && eligibleForTiling) {
        return notifyWindowOpened(canonicalId, newScreenId, minSize, /*focusEligible=*/false);
    }
    return false;
}

bool PlacementTilingHandler::isVisibleOnOwnOutput(const WindowSnapshot& snap, const QString& activeActivity) const
{
    if (!m_host || !snap.isValid() || hasState(snap.state, WindowStateFlags::Minimized)) {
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

WindowId PlacementTilingHandler::resolveWindow(const QString& canonicalId) const
{
    if (canonicalId.isEmpty()) {
        return {};
    }
    if (m_windowResolver) {
        return m_windowResolver(canonicalId);
    }
    if (!m_host) {
        return {};
    }
    WindowId id = m_host->findWindowByStableId(canonicalId);
    if (id.isValid()) {
        return id;
    }
    const QStringView targetSuffix = detail::extractWindowSuffixView(canonicalId);
    if (targetSuffix.size() != canonicalId.size()) {
        id = m_host->findWindowByStableId(detail::nonOwningString(targetSuffix));
        if (id.isValid()) {
            return id;
        }
    }
    const QVector<WindowId> order = m_host->stackingOrder();
    QVector<WindowSnapshot> snaps;
    m_host->fillWindowSnapshots(order, snaps);
    for (const WindowSnapshot& snap : std::as_const(snaps)) {
        if (!snap.stableId.isEmpty() && detail::extractWindowSuffixView(snap.stableId) == targetSuffix) {
            return snap.id;
        }
    }
    return {};
}

WindowId PlacementTilingHandler::handleCursorMoved(const QPointF& pos, const QString& screenId)
{
    if (!m_focusFollowsMouse || !m_host || !isManagedScreen(screenId)) {
        return {};
    }
    if (m_host->isShowingDesktop()) {
        return {};
    }

    const WindowId activeId = m_host->activeWindow();
    std::optional<WindowSnapshot> activeSnap;
    if (activeId.isValid()) {
        activeSnap = m_host->windowSnapshot(activeId);
        if (activeSnap.has_value()) {
            const bool isOverlay = m_isPassthroughOverlay && m_isPassthroughOverlay(*activeSnap);
            if (!isOverlay && activeSnap->screenId == screenId && !isSnapshotTiled(*activeSnap)) {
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
        if (snap->screenId != screenId || !isSnapshotTiled(*snap)) {
            // The topmost visible window under the cursor is floating, a dialog, or on
            // another screen. Do not steal focus through it.
            return {};
        }
        if (id == activeId) {
            return {};
        }
        m_host->activateWindow(id);
        return id;
    }
    return {};
}

WindowId PlacementTilingHandler::handleFocusWindowRequested(const QString& canonicalId)
{
    if (!m_host || canonicalId.isEmpty() || m_host->isShowingDesktop()) {
        return {};
    }
    const WindowId id = resolveWindow(canonicalId);
    if (!id.isValid()) {
        return {};
    }
    const std::optional<WindowSnapshot> snap = m_host->windowSnapshot(id);
    if (!snap.has_value() || !isVisibleOnOwnOutput(*snap, m_host->currentActivity())) {
        return {};
    }
    m_host->raiseWindow(id);
    m_host->activateWindow(id);
    return id;
}

void PlacementTilingHandler::clear()
{
    m_managedScreens.clear();
    m_scrollingScreens.clear();
    m_tiledByScreen.clear();
    m_tiledScreenByWindow.clear();
    m_tiledCanonicalBySuffix.clear();
    m_notifiedWindowScreens.clear();
    m_fullscreenHoldWindows.clear();
    m_desktopMoveStash = DesktopMoveStash{};
}

} // namespace PhosphorCompositor
