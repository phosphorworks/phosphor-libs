// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/PlacementSnapAssistHandler.h>
#include <PhosphorCompositor/SnapAssistFilter.h>

#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/ZoneMarshalling.h>

#include <QHash>
#include <QPointer>
#include <QStringList>

namespace PhosphorCompositor {

PlacementSnapAssistHandler::PlacementSnapAssistHandler(IHost* host, IPlacementTransport* transport)
    : m_host(host)
    , m_transport(transport)
{
}

bool PlacementSnapAssistHandler::isReady() const
{
    if (!m_host || !m_transport) {
        return false;
    }
    return !m_readyCheck || m_readyCheck();
}

qreal PlacementSnapAssistHandler::outputScaleForScreen(const QString& screenId) const
{
    if (!m_host || screenId.isEmpty()) {
        return 1.0;
    }
    const QVector<OutputSnapshot> outs = m_host->outputs();
    for (const OutputSnapshot& out : outs) {
        if (out.screenId == screenId || ::PhosphorIdentity::VirtualScreenId::samePhysical(out.screenId, screenId)) {
            return out.scale > 0.0 ? out.scale : 1.0;
        }
    }
    return 1.0;
}

void PlacementSnapAssistHandler::showContinuationIfNeeded(const QString& screenId,
                                                          const QString& requireSnappedWindowId)
{
    if (screenId.isEmpty() || !m_enabled || !isReady()) {
        return;
    }
    m_transport->callAsync(&m_replyGuard, PhosphorProtocol::Service::Interface::WindowTracking,
                           QStringLiteral("getEmptyZones"), {screenId},
                           [this, screenId, requireSnappedWindowId](const TransportReply& reply) {
                               if (!m_enabled || !isReady()) {
                                   return;
                               }
                               const auto emptyZones = reply.ok ? reply.argAt<PhosphorProtocol::EmptyZoneList>(0)
                                                                : PhosphorProtocol::EmptyZoneList{};
                               if (!reply.ok || emptyZones.isEmpty()) {
                                   return;
                               }
                               asyncShow(requireSnappedWindowId, screenId, emptyZones, requireSnappedWindowId);
                           });
}

void PlacementSnapAssistHandler::asyncShow(const QString& excludeWindowId, const QString& screenId,
                                           const PhosphorProtocol::EmptyZoneList& emptyZones,
                                           const QString& requireSnappedWindowId)
{
    if (screenId.isEmpty() || emptyZones.isEmpty() || !isReady()) {
        return;
    }
    m_transport->callAsync(
        &m_replyGuard, PhosphorProtocol::Service::Interface::WindowTracking, QStringLiteral("getSnappedWindows"), {},
        [this, excludeWindowId, screenId, emptyZones, requireSnappedWindowId](const TransportReply& reply) {
            if (!isReady() || !reply.ok) {
                return;
            }
            QSet<QString> snappedWindowIds;
            const QStringList snappedList = reply.argAt<QStringList>(0);
            snappedWindowIds.reserve(snappedList.size());
            for (const QString& id : snappedList) {
                snappedWindowIds.insert(id);
            }
            if (!requireSnappedWindowId.isEmpty() && !snappedWindowIds.contains(requireSnappedWindowId)) {
                return;
            }
            PhosphorProtocol::SnapAssistCandidateList candidates =
                buildCandidates(excludeWindowId, screenId, snappedWindowIds);
            if (candidates.isEmpty() || !isReady()) {
                return;
            }
            if (m_beforeShowHook) {
                const QPointer<QObject> alive(&m_replyGuard);
                m_beforeShowHook(screenId, emptyZones, candidates, outputScaleForScreen(screenId));
                if (alive.isNull() || !isReady()) {
                    return;
                }
            }
            m_transport->callFireAndForget(&m_replyGuard, PhosphorProtocol::Service::Interface::Overlay,
                                           QStringLiteral("showSnapAssist"),
                                           {screenId, QVariant::fromValue(emptyZones), QVariant::fromValue(candidates)},
                                           QStringLiteral("showSnapAssist"));
        });
}

PhosphorProtocol::SnapAssistCandidateList
PlacementSnapAssistHandler::buildCandidates(const QString& excludeWindowId, const QString& screenId,
                                            const QSet<QString>& snappedWindowIds) const
{
    if (!m_host) {
        return {};
    }
    PhosphorProtocol::SnapAssistCandidateList candidates =
        SnapAssistFilter::buildCandidates(m_host, excludeWindowId, screenId, snappedWindowIds, m_windowFilter);
    if (!m_handleResolver || candidates.isEmpty()) {
        return candidates;
    }

    const QVector<WindowId> order = m_host->stackingOrder();
    QVector<WindowSnapshot> snapshots;
    m_host->fillWindowSnapshots(order, snapshots);

    QHash<QString, const WindowSnapshot*> byStableId;
    byStableId.reserve(snapshots.size());
    for (const WindowSnapshot& snap : std::as_const(snapshots)) {
        if (!snap.stableId.isEmpty()) {
            byStableId.insert(snap.stableId, &snap);
        }
    }
    for (auto& c : candidates) {
        if (const WindowSnapshot* snap = byStableId.value(c.windowId, nullptr)) {
            c.compositorHandle = m_handleResolver(*snap);
        }
    }
    return candidates;
}

} // namespace PhosphorCompositor
