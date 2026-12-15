// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/HostTypes.h>

#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QtTypes>

#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace PhosphorCompositor {

/**
 * @brief Observer interface for compositor host lifecycle and input events.
 *
 * Pure C++ observer with default no-op overrides. Hosts deliver events
 * directly without QObject inheritance or signal/slot marshalling on the hot
 * path. Observers must call IHost::removeObserver() before destruction.
 */
class PHOSPHORCOMPOSITOR_EXPORT IHostObserver
{
public:
    IHostObserver() = default;
    virtual ~IHostObserver() = default;

    IHostObserver(const IHostObserver&) = delete;
    IHostObserver& operator=(const IHostObserver&) = delete;
    IHostObserver(IHostObserver&&) = delete;
    IHostObserver& operator=(IHostObserver&&) = delete;

    virtual void onWindowAdded(WindowId /*id*/)
    {
    }

    virtual void onWindowClosed(WindowId /*id*/)
    {
    }

    virtual void onWindowChanged(WindowId /*id*/, WindowChangeFlags /*changes*/)
    {
    }

    virtual void onWindowMoveResizeStarted(WindowId /*id*/, bool /*isResize*/, MoveResizeEdge /*edges*/)
    {
    }

    virtual void onWindowMoveResizeEnded(WindowId /*id*/, bool /*isResize*/)
    {
    }

    virtual void onOutputsChanged()
    {
    }

    virtual void onCurrentDesktopChanged(const QString& /*desktopId*/, OutputId /*outputId*/)
    {
    }

    virtual void onCurrentActivityChanged(const QString& /*activityId*/)
    {
    }

    virtual void onShowDesktopChanged(bool /*active*/)
    {
    }

    virtual void onOutputTimerFired(OutputId /*outputId*/, TimerToken /*token*/)
    {
    }
};

/**
 * @brief Compositor host abstraction for shared placement handlers.
 *
 * Replaces ICompositorBridge with typed generational identities (WindowId and
 * OutputId), explicit liveness checks, flat value snapshots, and zero D-Bus or
 * QObject coupling.
 *
 * Contracts:
 * - Const query methods MUST NOT synchronously dispatch host events or re-enter
 *   observers.
 * - Mutating commands (applyGeometry, moveToOutput, ...) MAY synchronously or
 *   asynchronously trigger observer notifications. Callers order their own
 *   state transitions around them.
 * - Passing a stale or invalid WindowId or OutputId to any command or query is
 *   safe and never dereferences freed host memory. Queries return false,
 *   std::nullopt, or an invalid ID. Commands are no-ops.
 */
class PHOSPHORCOMPOSITOR_EXPORT IHost
{
public:
    IHost() = default;
    virtual ~IHost() = default;

    IHost(const IHost&) = delete;
    IHost& operator=(const IHost&) = delete;
    IHost(IHost&&) = delete;
    IHost& operator=(IHost&&) = delete;

    // ═══════════════════════════════════════════════════════════════════
    // Observers
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief Register an observer for host events.
     *
     * Ignores nullptr and duplicate registrations. Re-entrant calls from inside
     * an observer callback are safe, and the newly added observer does not
     * receive the in-flight event.
     */
    virtual void addObserver(IHostObserver* observer) = 0;

    /**
     * @brief Unregister a previously registered observer.
     *
     * Ignores nullptr and unknown observers. Re-entrant calls from inside an
     * observer callback are safe, and the removed observer receives no further
     * callbacks, including for the in-flight dispatch.
     */
    virtual void removeObserver(IHostObserver* observer) = 0;

    // ═══════════════════════════════════════════════════════════════════
    // Liveness & Snapshots (const, non-reentrant)
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] virtual bool isWindowAlive(WindowId id) const = 0;
    [[nodiscard]] virtual bool isOutputAlive(OutputId id) const = 0;

    [[nodiscard]] virtual std::optional<WindowSnapshot> windowSnapshot(WindowId id) const = 0;
    [[nodiscard]] virtual std::optional<OutputSnapshot> outputSnapshot(OutputId id) const = 0;

    /// Live managed windows in stacking order (bottom to top).
    [[nodiscard]] virtual QVector<WindowId> stackingOrder() const = 0;

    [[nodiscard]] virtual WindowId activeWindow() const = 0;
    [[nodiscard]] virtual QPointF cursorPosition() const = 0;

    /// All currently active outputs.
    [[nodiscard]] virtual QVector<OutputSnapshot> outputs() const = 0;

    /// Output containing @p point in logical desktop coordinates, or invalid OutputId.
    [[nodiscard]] virtual OutputId outputAt(const QPointF& point) const = 0;

    /// Active desktop identifier (pass invalid OutputId{} for the global active desktop).
    [[nodiscard]] virtual QString currentDesktop(OutputId outputId) const = 0;

    /// Active activity identifier, or an empty string on compositors without activities.
    [[nodiscard]] virtual QString currentActivity() const = 0;

    [[nodiscard]] virtual bool isShowingDesktop() const = 0;

    /**
     * @brief Batch-fill live window snapshots into a caller-owned buffer.
     *
     * Clears @p out without releasing its capacity, then appends snapshots for
     * every live window in @p ids (skipping stale or invalid IDs). Hosts backed
     * by flat tables may override this to avoid per-window virtual dispatch.
     */
    virtual void fillWindowSnapshots(std::span<const WindowId> ids, QVector<WindowSnapshot>& out) const
    {
        out.clear();
        if (out.capacity() < static_cast<qsizetype>(ids.size())) {
            out.reserve(static_cast<qsizetype>(ids.size()));
        }
        for (const WindowId id : ids) {
            if (auto snap = windowSnapshot(id); snap.has_value()) {
                out.push_back(std::move(*snap));
            }
        }
    }

    /**
     * @brief Find the live window with exact stable identifier @p stableId.
     *
     * Returns an invalid WindowId{} when no live window matches. Hosts with a
     * reverse lookup table may override this to avoid walking stackingOrder().
     */
    [[nodiscard]] virtual WindowId findWindowByStableId(const QString& stableId) const
    {
        if (stableId.isEmpty()) {
            return {};
        }
        const QVector<WindowId> order = stackingOrder();
        for (const WindowId id : order) {
            if (auto snap = windowSnapshot(id); snap.has_value() && snap->stableId == stableId) {
                return id;
            }
        }
        return {};
    }

    // ═══════════════════════════════════════════════════════════════════
    // Window Commands
    // ═══════════════════════════════════════════════════════════════════

    virtual void applyGeometry(WindowId id, const QRectF& geometry, GeometryApplyFlags flags) = 0;
    virtual void moveToOutput(WindowId id, OutputId outputId) = 0;
    virtual void moveToDesktop(WindowId id, const QString& desktopId) = 0;
    virtual void setMaximized(WindowId id, bool horizontal, bool vertical) = 0;
    virtual void setFullscreen(WindowId id, bool fullscreen) = 0;
    virtual void setKeepAbove(WindowId id, bool keepAbove) = 0;
    virtual void setKeepBelow(WindowId id, bool keepBelow) = 0;
    virtual void setNoBorder(WindowId id, bool noBorder) = 0;
    virtual void activateWindow(WindowId id) = 0;
    virtual void raiseWindow(WindowId id) = 0;

    // ═══════════════════════════════════════════════════════════════════
    // Clock, Per-Output Timers, and Repaint
    // ═══════════════════════════════════════════════════════════════════

    /// Monotonic clock in milliseconds.
    [[nodiscard]] virtual std::int64_t monotonicMs() const = 0;

    /**
     * @brief Schedule a single-shot timer associated with @p outputId.
     *
     * @p delayMs is in milliseconds. Values less than or equal to 0 clamp to
     * 0 ms and fire on the next event-loop turn. Returns an invalid
     * TimerToken{} when @p outputId is invalid or dead. When the timer fires,
     * observers receive onOutputTimerFired(outputId, token). Pending timers for
     * an output cancel automatically if that output disappears before firing.
     */
    [[nodiscard]] virtual TimerToken scheduleOutputTimer(OutputId outputId, int delayMs) = 0;

    /// Cancel a pending timer token (no-op if already fired or unknown).
    virtual void cancelOutputTimer(TimerToken token) = 0;

    /// Request a repaint of @p outputId (or all outputs if invalid).
    virtual void requestRepaint(OutputId outputId) = 0;
};

} // namespace PhosphorCompositor
