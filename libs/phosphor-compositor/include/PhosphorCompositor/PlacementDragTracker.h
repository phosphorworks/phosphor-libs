// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>

#include <QPointF>
#include <QRectF>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace PhosphorCompositor {

/// Pure C++ observer receiving placement drag lifecycle notifications from
/// PlacementDragTracker without QObject overhead on the hot path.
class PHOSPHORCOMPOSITOR_EXPORT IPlacementDragObserver
{
public:
    IPlacementDragObserver() = default;
    virtual ~IPlacementDragObserver() = default;

    IPlacementDragObserver(const IPlacementDragObserver&) = delete;
    IPlacementDragObserver& operator=(const IPlacementDragObserver&) = delete;
    IPlacementDragObserver(IPlacementDragObserver&&) = delete;
    IPlacementDragObserver& operator=(IPlacementDragObserver&&) = delete;

    virtual void onDragStarted(WindowId /*window*/, const QString& /*stableId*/, const QRectF& /*frameGeometry*/)
    {
    }

    virtual void onDragMoved(const QString& /*stableId*/, const QPointF& /*cursorPos*/)
    {
    }

    /// @p window is invalid when the drag ended because the window closed.
    virtual void onDragStopped(WindowId /*window*/, const QString& /*stableId*/, bool /*cancelled*/)
    {
    }
};

/**
 * @brief Host-agnostic interactive window drag tracker over IHost.
 *
 * Tracks interactive move/resize state and emits throttled drag lifecycle
 * notifications to an IPlacementDragObserver using typed generational handles
 * (WindowId, OutputId) and the host's monotonic clock.
 *
 * The tracker observes the host via IHostObserver (caller registers and
 * unregisters it, or drives onWindowMoveResizeStarted / Ended / Closed
 * directly).
 */
class PHOSPHORCOMPOSITOR_EXPORT PlacementDragTracker final : public IHostObserver
{
public:
    /// Predicate deciding whether a window is eligible for placement drag tracking.
    using WindowFilter = std::function<bool(const WindowSnapshot&)>;

    /// Optional hook providing the compositor's exact grab anchor point at drag
    /// start (for touch or client-initiated moves). Defaults to cursorPosition().
    using AnchorResolver = std::function<std::optional<QPointF>(WindowId)>;

    /// Default throttle interval for onDragMoved (~30 Hz, 32 ms).
    static constexpr std::int64_t kDefaultMoveThrottleMs = 32;

    explicit PlacementDragTracker(IHost* host, IPlacementDragObserver* observer = nullptr,
                                  std::int64_t moveThrottleMs = kDefaultMoveThrottleMs);
    ~PlacementDragTracker() override = default;

    PlacementDragTracker(const PlacementDragTracker&) = delete;
    PlacementDragTracker& operator=(const PlacementDragTracker&) = delete;
    PlacementDragTracker(PlacementDragTracker&&) = delete;
    PlacementDragTracker& operator=(PlacementDragTracker&&) = delete;

    void setObserver(IPlacementDragObserver* observer) noexcept
    {
        m_observer = observer;
    }

    void setWindowFilter(WindowFilter filter)
    {
        m_windowFilter = std::move(filter);
    }

    void setAnchorResolver(AnchorResolver resolver)
    {
        m_anchorResolver = std::move(resolver);
    }

    /// Update whether any pointer button is currently held so pointer vs
    /// keyboard/touch drags are distinguished at move start.
    void setPointerButtonsHeld(bool held) noexcept
    {
        m_pointerButtonsHeld = held;
    }

    // ═══════════════════════════════════════════════════════════════════
    // State queries
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] bool isDragging() const noexcept
    {
        return m_draggedWindow.isValid();
    }

    /// True while the host holds an active interactive move or resize, even for
    /// a resize or filter-rejected window that is not tracked as a placement drag.
    [[nodiscard]] bool compositorMoveResizeActive() const noexcept
    {
        return m_interactiveWindow.isValid();
    }

    [[nodiscard]] WindowId draggedWindow() const noexcept
    {
        return m_draggedWindow;
    }

    [[nodiscard]] const QString& draggedStableId() const noexcept
    {
        return m_draggedStableId;
    }

    [[nodiscard]] QPointF lastCursorPos() const noexcept
    {
        return m_lastCursorPos;
    }

    /// True when the current drag began with at least one pointer button held.
    [[nodiscard]] bool pointerDrag() const noexcept
    {
        return m_pointerDrag;
    }

    /// Effective drop/tick point: cursor position once the pointer moves, else
    /// the grab anchor carried with the window frame (for touch or tablet drags).
    [[nodiscard]] QPointF dragPoint() const;

    // ═══════════════════════════════════════════════════════════════════
    // Host event entry points (IHostObserver)
    // ═══════════════════════════════════════════════════════════════════

    void onWindowMoveResizeStarted(WindowId id, bool isResize, MoveResizeEdge edges) override;
    void onWindowMoveResizeEnded(WindowId id, bool isResize) override;
    void onWindowClosed(WindowId id) override;

    /// Adopt an interactive move/resize already in flight when wiring a window.
    /// Updates compositorMoveResizeActive() only and does not synthesize onDragStarted.
    void noteExistingMoveResize(WindowId id);

    /// Update cursor position during a drag, emitting throttled onDragMoved.
    void updateCursorPosition(const QPointF& cursorPos);

    /// End the tracked drag immediately (for example on primary button release
    /// while the compositor keeps the interactive move open for other buttons).
    void forceEnd(const QPointF& cursorPos);

    /// Clear all local state silently without emitting onDragStopped.
    /// Intended for teardown or compositor-loss recovery only.
    void reset() noexcept;

private:
    void finishDrag(bool cancelled);
    void pruneDeadInteractiveWindow() noexcept;
    bool cancelDeadDraggedWindow();
    [[nodiscard]] static int encodeRequestedMaximize(WindowStateFlags state) noexcept;

    IHost* m_host = nullptr;
    IPlacementDragObserver* m_observer = nullptr;
    WindowFilter m_windowFilter;
    AnchorResolver m_anchorResolver;

    WindowId m_draggedWindow;
    WindowId m_interactiveWindow;
    OutputId m_dragStartOutputId;
    QString m_draggedStableId;
    QPointF m_lastCursorPos;
    QRectF m_dragStartFrame;
    QPointF m_dragStartAnchor;
    std::int64_t m_moveThrottleMs = kDefaultMoveThrottleMs;
    std::int64_t m_lastMoveEmitMs = 0;
    int m_dragStartMaximizeMode = 0;
    bool m_pointerMoved = false;
    bool m_pointerDrag = false;
    bool m_pointerButtonsHeld = false;
};

} // namespace PhosphorCompositor
