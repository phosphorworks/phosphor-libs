// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PlacementHelpers_p.h"
#include "SnapAssistFilter_p.h"

#include <PhosphorCompositor/PlacementSnapAssistHandler.h>
#include <PhosphorCompositor/SnapAssistFilter.h>

#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/ZoneMarshalling.h>

#include <QHash>
#include <QPointer>
#include <QStringView>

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
        &m_replyGuard, PhosphorProtocol::Service::Interface::WindowTracking, QStringLiteral("getSnapAssistCandidates"),
        {screenId, excludeWindowId, requireSnappedWindowId}, [this, screenId, emptyZones](const TransportReply& reply) {
            if (!isReady() || !reply.ok) {
                return;
            }
            PhosphorProtocol::SnapAssistCandidateList candidates =
                reply.argAt<PhosphorProtocol::SnapAssistCandidateList>(0);
            if (candidates.isEmpty()) {
                return;
            }
            if ((m_handleResolver || m_windowFilter) && m_host) {
                const QVector<WindowId> order = m_host->stackingOrder();
                QVector<WindowSnapshot> snapshots;
                m_host->fillWindowSnapshots(order, snapshots);

                QHash<QStringView, const WindowSnapshot*> byStableId;
                QHash<QStringView, const WindowSnapshot*> bySuffix;
                byStableId.reserve(snapshots.size());
                bySuffix.reserve(snapshots.size());
                for (const WindowSnapshot& snap : std::as_const(snapshots)) {
                    if (snap.stableId.isEmpty()) {
                        continue;
                    }
                    byStableId.insert(QStringView(snap.stableId), &snap);
                    bySuffix.insert(detail::extractWindowSuffixView(snap.stableId), &snap);
                }

                PhosphorProtocol::SnapAssistCandidateList filtered;
                filtered.reserve(candidates.size());
                for (auto& c : candidates) {
                    const WindowSnapshot* snap = byStableId.value(QStringView(c.windowId), nullptr);
                    if (!snap) {
                        snap = bySuffix.value(detail::extractWindowSuffixView(c.windowId), nullptr);
                    }
                    if (m_windowFilter && (!snap || !m_windowFilter(*snap))) {
                        continue;
                    }
                    if (m_handleResolver && snap && c.compositorHandle.isEmpty()) {
                        c.compositorHandle = m_handleResolver(*snap);
                    }
                    filtered.push_back(std::move(c));
                }
                candidates = std::move(filtered);
            }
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
    return SnapAssistFilter::detail::buildCandidatesImpl(m_host, excludeWindowId, screenId, snappedWindowIds,
                                                         m_windowFilter, m_handleResolver);
}

} // namespace PhosphorCompositor
