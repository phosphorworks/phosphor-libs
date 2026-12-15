// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/SnapAssistFilter.h>

#include <PhosphorIdentity/VirtualScreenId.h>

#include <QHash>

namespace PhosphorCompositor {
namespace SnapAssistFilter {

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
