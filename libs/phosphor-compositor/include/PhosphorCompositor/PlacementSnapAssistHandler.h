// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorProtocol/ZoneTypes.h>

#include <QObject>
#include <QSet>
#include <QString>

#include <functional>

namespace PhosphorCompositor {

/**
 * @brief Host-agnostic Snap Assist continuation handler over IHost and IPlacementTransport.
 *
 * Queries empty zones and candidate windows through IPlacementTransport
 * (`WindowTracking.getSnapAssistCandidates`), optionally filters and enriches
 * host handles over IHost, invokes the host capture hook, and sends
 * Overlay.showSnapAssist.
 */
class PHOSPHORCOMPOSITOR_EXPORT PlacementSnapAssistHandler
{
public:
    /// Predicate deciding whether a window snapshot is eligible as a candidate.
    using WindowFilter = std::function<bool(const WindowSnapshot&)>;

    /// Optional readiness gate (for example D-Bus daemon availability).
    using ReadyCheck = std::function<bool()>;

    /// Optional resolver mapping a live WindowSnapshot to its host-specific
    /// compositorHandle string (for example a UUID or numeric handle token).
    using HandleResolver = std::function<QString(const WindowSnapshot&)>;

    /// Optional hook invoked right before Overlay.showSnapAssist is sent so
    /// the host can schedule thumbnail capture for the candidates.
    using BeforeShowHook =
        std::function<void(const QString& screenId, const PhosphorProtocol::EmptyZoneList& emptyZones,
                           const PhosphorProtocol::SnapAssistCandidateList& candidates, qreal outputScale)>;

    PlacementSnapAssistHandler(IHost* host, IPlacementTransport* transport);
    ~PlacementSnapAssistHandler() = default;

    PlacementSnapAssistHandler(const PlacementSnapAssistHandler&) = delete;
    PlacementSnapAssistHandler& operator=(const PlacementSnapAssistHandler&) = delete;
    PlacementSnapAssistHandler(PlacementSnapAssistHandler&&) = delete;
    PlacementSnapAssistHandler& operator=(PlacementSnapAssistHandler&&) = delete;

    void setEnabled(bool enabled) noexcept
    {
        m_enabled = enabled;
    }

    [[nodiscard]] bool isEnabled() const noexcept
    {
        return m_enabled;
    }

    void setWindowFilter(WindowFilter filter)
    {
        m_windowFilter = std::move(filter);
    }

    void setReadyCheck(ReadyCheck check)
    {
        m_readyCheck = std::move(check);
    }

    void setHandleResolver(HandleResolver resolver)
    {
        m_handleResolver = std::move(resolver);
    }

    void setBeforeShowHook(BeforeShowHook hook)
    {
        m_beforeShowHook = std::move(hook);
    }

    /// Query empty zones for @p screenId and open Snap Assist when candidates exist.
    /// If @p requireSnappedWindowId is non-empty, the engine opens Snap Assist only
    /// when that window is snapped and excludes it from the candidate list.
    void showContinuationIfNeeded(const QString& screenId, const QString& requireSnappedWindowId = {});

    /// Query WindowTracking.getSnapAssistCandidates, run the optional host filter
    /// and handle-resolver pass, invoke the capture hook, and send Overlay.showSnapAssist.
    void asyncShow(const QString& excludeWindowId, const QString& screenId,
                   const PhosphorProtocol::EmptyZoneList& emptyZones, const QString& requireSnappedWindowId = {});

    /// Build the candidate list synchronously from the current host snapshots.
    [[nodiscard]] PhosphorProtocol::SnapAssistCandidateList
    buildCandidates(const QString& excludeWindowId, const QString& screenId,
                    const QSet<QString>& snappedWindowIds) const;

private:
    [[nodiscard]] bool isReady() const;
    [[nodiscard]] qreal outputScaleForScreen(const QString& screenId) const;

    IHost* m_host = nullptr;
    IPlacementTransport* m_transport = nullptr;
    bool m_enabled = false;
    WindowFilter m_windowFilter;
    ReadyCheck m_readyCheck;
    HandleResolver m_handleResolver;
    BeforeShowHook m_beforeShowHook;
    QObject m_replyGuard;
};

} // namespace PhosphorCompositor
