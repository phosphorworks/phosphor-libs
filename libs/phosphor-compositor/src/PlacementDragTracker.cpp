// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/PlacementDragTracker.h>

#include <PhosphorCompositor/GestureEndDecisions.h>

namespace PhosphorCompositor {

PlacementDragTracker::PlacementDragTracker(IHost* host, IPlacementDragObserver* observer, std::int64_t moveThrottleMs)
    : m_host(host)
    , m_observer(observer)
    , m_moveThrottleMs(moveThrottleMs < 0 ? 0 : moveThrottleMs)
{
}

int PlacementDragTracker::encodeRequestedMaximize(WindowStateFlags state) noexcept
{
    int mode = 0;
    // Matches the compositor MaximizeMode bit layout: Vertical = 1, Horizontal = 2, Full = 3.
    if (hasState(state, WindowStateFlags::RequestedMaximizedVertical)) {
        mode |= 1;
    }
    if (hasState(state, WindowStateFlags::RequestedMaximizedHorizontal)) {
        mode |= 2;
    }
    return mode;
}

void PlacementDragTracker::pruneDeadInteractiveWindow() noexcept
{
    if (m_interactiveWindow.isValid() && (!m_host || !m_host->isWindowAlive(m_interactiveWindow))) {
        m_interactiveWindow = WindowId{};
    }
}

bool PlacementDragTracker::cancelDeadDraggedWindow()
{
    if (!m_draggedWindow.isValid()) {
        return false;
    }
    if (m_host && m_host->isWindowAlive(m_draggedWindow)) {
        return false;
    }
    const WindowId deadId = m_draggedWindow;
    const QString stableId = m_draggedStableId;
    if (m_interactiveWindow == deadId) {
        m_interactiveWindow = WindowId{};
    }
    m_draggedWindow = WindowId{};
    m_draggedStableId.clear();
    if (m_observer) {
        m_observer->onDragStopped(WindowId{}, stableId, /*cancelled=*/true);
    }
    return true;
}

void PlacementDragTracker::onWindowMoveResizeStarted(WindowId id, bool isResize, MoveResizeEdge /*edges*/)
{
    if (!id.isValid() || !m_host) {
        return;
    }

    pruneDeadInteractiveWindow();
    cancelDeadDraggedWindow();

    const std::optional<WindowSnapshot> snap = m_host->windowSnapshot(id);
    if (!snap.has_value() || !snap->isValid()) {
        return;
    }

    // Stamp the compositor's interactive move/resize state before any tracking
    // filter so resizes and filter-rejected windows still report active.
    // Do not overwrite an active drag's interactive window with a second window.
    if (!m_draggedWindow.isValid() || m_draggedWindow == id) {
        m_interactiveWindow = id;
    }

    if (isResize || hasState(snap->state, WindowStateFlags::InteractiveResize)) {
        return;
    }
    if (m_windowFilter && !m_windowFilter(*snap)) {
        return;
    }
    if (m_draggedWindow.isValid()) {
        return;
    }

    // Resolve host and callback inputs into locals before committing state so
    // a re-entrant anchor resolver cannot observe half-initialized members.
    const QPointF startCursor = m_host->cursorPosition();
    QPointF startAnchor = startCursor;
    if (m_anchorResolver) {
        const std::optional<QPointF> anchor = m_anchorResolver(id);
        if (anchor.has_value()) {
            startAnchor = *anchor;
        }
    }
    if (!m_host->isWindowAlive(id) || m_draggedWindow.isValid()) {
        return;
    }

    const QString startedStableId = snap->stableId;
    const QRectF startedFrame = snap->frameGeometry;

    m_interactiveWindow = id;
    m_draggedWindow = id;
    m_draggedStableId = startedStableId;
    m_lastCursorPos = startCursor;
    m_dragStartFrame = startedFrame;
    m_dragStartAnchor = startAnchor;
    m_dragStartMaximizeMode = encodeRequestedMaximize(snap->state);
    m_dragStartOutputId = snap->outputId;
    m_pointerMoved = false;
    m_pointerDrag = m_pointerButtonsHeld;
    m_lastMoveEmitMs = m_host->monotonicMs();

    if (m_observer) {
        m_observer->onDragStarted(id, startedStableId, startedFrame);
    }
}

void PlacementDragTracker::noteExistingMoveResize(WindowId id)
{
    pruneDeadInteractiveWindow();
    if (!id.isValid() || m_interactiveWindow.isValid() || !m_host) {
        return;
    }
    const std::optional<WindowSnapshot> snap = m_host->windowSnapshot(id);
    if (!snap.has_value() || !snap->isValid()) {
        return;
    }
    if (hasAnyState(snap->state, WindowStateFlags::InteractiveMove | WindowStateFlags::InteractiveResize)) {
        m_interactiveWindow = id;
    }
}

void PlacementDragTracker::onWindowMoveResizeEnded(WindowId id, bool /*isResize*/)
{
    if (id.isValid() && id == m_interactiveWindow) {
        m_interactiveWindow = WindowId{};
    }
    if (!id.isValid() || id != m_draggedWindow) {
        return;
    }

    if (!m_host || !m_host->isWindowAlive(id)) {
        const QString stableId = m_draggedStableId;
        m_draggedWindow = WindowId{};
        m_draggedStableId.clear();
        if (m_observer) {
            m_observer->onDragStopped(WindowId{}, stableId, /*cancelled=*/true);
        }
        return;
    }

    const std::optional<WindowSnapshot> snap = m_host->windowSnapshot(id);
    if (!snap.has_value() || !snap->isValid()) {
        const QString stableId = m_draggedStableId;
        m_draggedWindow = WindowId{};
        m_draggedStableId.clear();
        if (m_observer) {
            m_observer->onDragStopped(WindowId{}, stableId, /*cancelled=*/true);
        }
        return;
    }

    const QRectF commanded = snap->pendingGeometry.isValid() ? snap->pendingGeometry : snap->frameGeometry;
    const bool endsOnStartOutput = m_dragStartOutputId.isValid() && snap->outputId == m_dragStartOutputId;
    const bool reverted = GestureEndDecisions::moveReverted(m_dragStartFrame, commanded, m_dragStartMaximizeMode,
                                                            encodeRequestedMaximize(snap->state), endsOnStartOutput);
    m_lastCursorPos = dragPoint();
    finishDrag(reverted);
}

QPointF PlacementDragTracker::dragPoint() const
{
    if (m_pointerMoved || !m_draggedWindow.isValid()) {
        return m_lastCursorPos;
    }
    if (!m_host || !m_dragStartFrame.isValid()) {
        return m_dragStartAnchor;
    }
    const std::optional<WindowSnapshot> snap = m_host->windowSnapshot(m_draggedWindow);
    if (!snap.has_value() || !snap->isValid() || !snap->frameGeometry.isValid()) {
        return m_dragStartAnchor;
    }
    return GestureEndDecisions::grabPointAt(m_dragStartAnchor, m_dragStartFrame.topLeft(),
                                            snap->frameGeometry.topLeft());
}

void PlacementDragTracker::updateCursorPosition(const QPointF& cursorPos)
{
    if (cancelDeadDraggedWindow() || !m_draggedWindow.isValid()) {
        return;
    }
    if (cursorPos != m_lastCursorPos) {
        m_pointerMoved = true;
    }
    m_lastCursorPos = cursorPos;

    if (!m_host || !m_observer) {
        return;
    }
    const std::int64_t nowMs = m_host->monotonicMs();
    if ((nowMs - m_lastMoveEmitMs) >= m_moveThrottleMs) {
        m_lastMoveEmitMs = nowMs;
        const QString stableId = m_draggedStableId;
        m_observer->onDragMoved(stableId, cursorPos);
    }
}

void PlacementDragTracker::forceEnd(const QPointF& cursorPos)
{
    if (cancelDeadDraggedWindow() || !m_draggedWindow.isValid()) {
        return;
    }
    m_lastCursorPos = cursorPos;
    finishDrag(/*cancelled=*/false);
}

void PlacementDragTracker::onWindowClosed(WindowId id)
{
    if (id.isValid() && id == m_interactiveWindow) {
        m_interactiveWindow = WindowId{};
    }
    if (id.isValid() && id == m_draggedWindow) {
        const QString stableId = m_draggedStableId;
        m_draggedWindow = WindowId{};
        m_draggedStableId.clear();
        if (m_observer) {
            m_observer->onDragStopped(WindowId{}, stableId, /*cancelled=*/true);
        }
    }
}

void PlacementDragTracker::finishDrag(bool cancelled)
{
    const WindowId windowToSnap = m_draggedWindow;
    const QString stableId = m_draggedStableId;

    // Clear state before notifying observers to prevent re-entrancy issues.
    m_draggedWindow = WindowId{};
    m_draggedStableId.clear();

    if (m_observer) {
        m_observer->onDragStopped(windowToSnap, stableId, cancelled);
    }
}

void PlacementDragTracker::reset() noexcept
{
    m_interactiveWindow = WindowId{};
    m_draggedWindow = WindowId{};
    m_dragStartOutputId = OutputId{};
    m_draggedStableId.clear();
    m_lastCursorPos = QPointF();
    m_dragStartFrame = QRectF();
    m_dragStartAnchor = QPointF();
    m_lastMoveEmitMs = 0;
    m_dragStartMaximizeMode = 0;
    m_pointerMoved = false;
    m_pointerDrag = false;
    m_pointerButtonsHeld = false;
}

} // namespace PhosphorCompositor
