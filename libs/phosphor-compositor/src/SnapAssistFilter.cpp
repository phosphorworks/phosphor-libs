// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "SnapAssistFilter_p.h"

#include <PhosphorCompositor/SnapAssistFilter.h>

#include <PhosphorIdentity/VirtualScreenId.h>

#include <QHash>
#include <QStringView>
#include <QVarLengthArray>

#include <cstdint>
#include <utility>

namespace PhosphorCompositor {
namespace SnapAssistFilter {

namespace detail {

PhosphorProtocol::SnapAssistCandidateList
buildCandidatesImpl(const IHost* host, const QString& excludeWindowId, const QString& screenId,
                    const QSet<QString>& snappedWindowIds,
                    const std::function<bool(const WindowSnapshot&)>& windowFilter,
                    const std::function<QString(const WindowSnapshot&)>& handleResolver)
{
    PhosphorProtocol::SnapAssistCandidateList candidates;
    if (!host) {
        return candidates;
    }

    const QVector<WindowId> order = host->stackingOrder();
    if (order.isEmpty()) {
        return candidates;
    }
    QVector<WindowSnapshot> snapshots;
    host->fillWindowSnapshots(order, snapshots);
    if (snapshots.isEmpty()) {
        return candidates;
    }

    const QString activeActivity = host->currentActivity();
    const QStringView targetPhysical =
        screenId.isEmpty() ? QStringView() : ::PhosphorIdentity::VirtualScreenId::extractPhysicalIdView(screenId);

    const auto isEligible = [&](const WindowSnapshot& snap) -> bool {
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

    const qsizetype count = snapshots.size();
    QVarLengthArray<std::uint8_t, 64> eligible(count, 0);
    QVarLengthArray<QStringView, 64> appIdViews(count);
    QHash<QStringView, int> appIdCounts;
    appIdCounts.reserve(count);

    for (qsizetype i = 0; i < count; ++i) {
        const WindowSnapshot& snap = snapshots.at(i);
        if (!isEligible(snap)) {
            continue;
        }
        eligible[i] = 1;
        const QStringView appId = snap.appId.isEmpty() ? ::PhosphorIdentity::WindowId::extractAppIdView(snap.stableId)
                                                       : QStringView(snap.appId);
        appIdViews[i] = appId;
        ++appIdCounts[appId];
    }

    QSet<QStringView> snappedAppIds;
    snappedAppIds.reserve(snappedWindowIds.size());
    for (const QString& snappedId : snappedWindowIds) {
        snappedAppIds.insert(::PhosphorIdentity::WindowId::extractAppIdView(snappedId));
    }

    QVarLengthArray<std::pair<OutputId, QString>, 4> desktopCache;
    const auto desktopForOutput = [&](OutputId outId) -> const QString& {
        for (const auto& entry : desktopCache) {
            if (entry.first == outId) {
                return entry.second;
            }
        }
        desktopCache.emplace_back(outId, host->currentDesktop(outId));
        return desktopCache.back().second;
    };

    candidates.reserve(count);
    for (qsizetype i = 0; i < count; ++i) {
        if (!eligible[i]) {
            continue;
        }
        const WindowSnapshot& snap = snapshots.at(i);
        if (hasState(snap.state, WindowStateFlags::Minimized)) {
            continue;
        }
        if (snap.stableId == excludeWindowId) {
            continue;
        }
        if (snappedWindowIds.contains(snap.stableId)) {
            continue;
        }

        const QStringView appId = appIdViews[i];
        if (snappedAppIds.contains(appId) && appIdCounts.value(appId, 0) <= 1) {
            continue;
        }

        if (!targetPhysical.isEmpty()
            && ::PhosphorIdentity::VirtualScreenId::extractPhysicalIdView(snap.screenId) != targetPhysical) {
            continue;
        }

        const QString& currentDesk = desktopForOutput(snap.outputId);
        if (!currentDesk.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllDesktops) && !snap.desktops.isEmpty()
            && !snap.desktops.contains(currentDesk)) {
            continue;
        }
        if (!activeActivity.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllActivities)
            && !snap.activities.isEmpty() && !snap.activities.contains(activeActivity)) {
            continue;
        }

        QString iconName;
        if (!snap.windowClass.isEmpty()) {
            iconName = ::PhosphorIdentity::WindowId::deriveShortName(snap.windowClass);
        } else if (!snap.appId.isEmpty()) {
            iconName = ::PhosphorIdentity::WindowId::deriveShortName(snap.appId);
        } else {
            iconName = ::PhosphorIdentity::WindowId::deriveShortName(appId.toString());
        }
        if (iconName.isEmpty()) {
            iconName = QStringLiteral("application-x-executable");
        }

        PhosphorProtocol::SnapAssistCandidate c;
        c.windowId = snap.stableId;
        c.icon = std::move(iconName);
        c.caption = snap.caption;
        if (handleResolver) {
            c.compositorHandle = handleResolver(snap);
        }
        candidates.push_back(std::move(c));
    }
    return candidates;
}

} // namespace detail

PhosphorProtocol::SnapAssistCandidateList
buildCandidates(const IHost* host, const QString& excludeWindowId, const QString& screenId,
                const QSet<QString>& snappedWindowIds, const std::function<bool(const WindowSnapshot&)>& windowFilter)
{
    return detail::buildCandidatesImpl(host, excludeWindowId, screenId, snappedWindowIds, windowFilter, {});
}

} // namespace SnapAssistFilter
} // namespace PhosphorCompositor
