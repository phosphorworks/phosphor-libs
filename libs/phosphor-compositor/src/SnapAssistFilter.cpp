// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/SnapAssistFilter.h>

#include <PhosphorIdentity/VirtualScreenId.h>

#include <QHash>

namespace PhosphorCompositor {
namespace SnapAssistFilter {

PhosphorProtocol::SnapAssistCandidateList buildCandidates(ICompositorBridge* bridge, const QString& excludeWindowId,
                                                          const QString& screenId,
                                                          const QSet<QString>& snappedWindowIds)
{
    PhosphorProtocol::SnapAssistCandidateList candidates;
    if (!bridge) {
        return candidates;
    }
    const auto allWindows = bridge->stackingOrder();

    // Pre-compute per-appId window counts for O(1) lookups in the main loop
    QHash<QString, int> appIdCounts;
    for (WindowHandle wh : allWindows) {
        if (wh && bridge->shouldHandleWindow(wh)) {
            QString otherId = bridge->windowId(wh);
            QString appId = ::PhosphorIdentity::WindowId::extractAppId(otherId);
            ++appIdCounts[appId];
        }
    }

    for (WindowHandle wh : allWindows) {
        if (!wh || !bridge->shouldHandleWindow(wh)) {
            continue;
        }

        WindowInfo info = bridge->windowInfo(wh);
        if (info.isMinimized || !info.isOnCurrentDesktop || !info.isOnCurrentActivity) {
            continue;
        }
        if (info.windowId == excludeWindowId) {
            continue;
        }
        if (snappedWindowIds.contains(info.windowId)) {
            continue;
        }

        // If this app is snapped (by appId), skip unless there are multiple windows of this app
        bool snappedByAppId = false;
        for (const QString& snappedId : snappedWindowIds) {
            if (::PhosphorIdentity::WindowId::extractAppId(snappedId) == info.appId) {
                snappedByAppId = true;
                break;
            }
        }
        if (snappedByAppId) {
            if (appIdCounts.value(info.appId, 0) <= 1) {
                continue;
            }
        }

        // Screen filter — match by physical monitor, not exact virtual-screen ID.
        // The empty-zones list is computed for one virtual screen, but the user's
        // candidate windows live across all sibling VS on the same physical
        // monitor; an exact-match here would strand snap-assist with zero
        // candidates whenever every window on the target VS happens to be
        // snapped (the common case after a layout cycle), even though the
        // adjacent VS has plenty of unsnapped candidates the user can drag in.
        // samePhysical strips the "/vs:N" suffix on both sides before comparing,
        // and is a no-op for plain physical IDs (single-monitor case).
        if (!screenId.isEmpty() && !::PhosphorIdentity::VirtualScreenId::samePhysical(info.screenId, screenId)) {
            continue;
        }

        // Prefer windowClass (WM_CLASS) for icon name; fall back to appId for XWayland
        // apps where windowClass may be empty.
        QString iconName =
            ::PhosphorIdentity::WindowId::deriveShortName(info.windowClass.isEmpty() ? info.appId : info.windowClass);
        if (iconName.isEmpty()) {
            iconName = QStringLiteral("application-x-executable");
        }

        PhosphorProtocol::SnapAssistCandidate c;
        c.windowId = info.windowId;
        // compositorHandle left empty — compositor-specific code fills it (e.g. KWin's internalId)
        c.icon = iconName;
        c.caption = info.caption;
        candidates.append(c);
    }
    return candidates;
}

PhosphorProtocol::SnapAssistCandidateList
buildCandidates(const IHost* host, const QString& excludeWindowId, const QString& screenId,
                const QSet<QString>& snappedWindowIds, const std::function<bool(const WindowSnapshot&)>& windowFilter)
{
    PhosphorProtocol::SnapAssistCandidateList candidates;
    if (!host) {
        return candidates;
    }

    const QVector<WindowId> order = host->stackingOrder();
    QVector<WindowSnapshot> snapshots;
    host->fillWindowSnapshots(order, snapshots);

    const QString activeActivity = host->currentActivity();

    auto isEligible = [&](const WindowSnapshot& snap) -> bool {
        if (!snap.isValid() || snap.stableId.isEmpty()) {
            return false;
        }
        if (windowFilter) {
            return windowFilter(snap);
        }
        return !hasRole(snap.role, WindowRoleFlags::Desktop) && !hasRole(snap.role, WindowRoleFlags::Dock)
            && !hasRole(snap.role, WindowRoleFlags::Popup) && !hasRole(snap.role, WindowRoleFlags::Splash)
            && !hasRole(snap.role, WindowRoleFlags::Special);
    };

    QHash<QString, int> appIdCounts;
    for (const WindowSnapshot& snap : std::as_const(snapshots)) {
        if (!isEligible(snap)) {
            continue;
        }
        const QString appId =
            snap.appId.isEmpty() ? ::PhosphorIdentity::WindowId::extractAppId(snap.stableId) : snap.appId;
        ++appIdCounts[appId];
    }

    QSet<QString> snappedAppIds;
    snappedAppIds.reserve(snappedWindowIds.size());
    for (const QString& snappedId : snappedWindowIds) {
        snappedAppIds.insert(::PhosphorIdentity::WindowId::extractAppId(snappedId));
    }

    for (const WindowSnapshot& snap : std::as_const(snapshots)) {
        if (!isEligible(snap)) {
            continue;
        }
        if (hasState(snap.state, WindowStateFlags::Minimized)) {
            continue;
        }

        const QString currentDesk = host->currentDesktop(snap.outputId);
        if (!currentDesk.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllDesktops) && !snap.desktops.isEmpty()
            && !snap.desktops.contains(currentDesk)) {
            continue;
        }
        if (!activeActivity.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllActivities)
            && !snap.activities.isEmpty() && !snap.activities.contains(activeActivity)) {
            continue;
        }

        if (snap.stableId == excludeWindowId) {
            continue;
        }
        if (snappedWindowIds.contains(snap.stableId)) {
            continue;
        }

        const QString appId =
            snap.appId.isEmpty() ? ::PhosphorIdentity::WindowId::extractAppId(snap.stableId) : snap.appId;
        if (snappedAppIds.contains(appId) && appIdCounts.value(appId, 0) <= 1) {
            continue;
        }

        if (!screenId.isEmpty() && !::PhosphorIdentity::VirtualScreenId::samePhysical(snap.screenId, screenId)) {
            continue;
        }

        QString iconName =
            ::PhosphorIdentity::WindowId::deriveShortName(snap.windowClass.isEmpty() ? appId : snap.windowClass);
        if (iconName.isEmpty()) {
            iconName = QStringLiteral("application-x-executable");
        }

        PhosphorProtocol::SnapAssistCandidate c;
        c.windowId = snap.stableId;
        c.icon = iconName;
        c.caption = snap.caption;
        candidates.append(c);
    }
    return candidates;
}

} // namespace SnapAssistFilter
} // namespace PhosphorCompositor
