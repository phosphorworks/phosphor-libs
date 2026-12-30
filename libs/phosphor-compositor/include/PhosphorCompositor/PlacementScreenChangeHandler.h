// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/GestureEndDecisions.h>
#include <PhosphorCompositor/HostTypes.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorProtocol/WindowTypes.h>

#include <QHash>
#include <QObject>
#include <QRect>
#include <QSet>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>

namespace PhosphorCompositor {

/// Pure C++ observer for host actions triggered by PlacementScreenChangeHandler.
class PHOSPHORCOMPOSITOR_EXPORT IPlacementScreenChangeObserver
{
public:
    IPlacementScreenChangeObserver() = default;
    virtual ~IPlacementScreenChangeObserver() = default;

    IPlacementScreenChangeObserver(const IPlacementScreenChangeObserver&) = delete;
    IPlacementScreenChangeObserver& operator=(const IPlacementScreenChangeObserver&) = delete;
    IPlacementScreenChangeObserver(IPlacementScreenChangeObserver&&) = delete;
    IPlacementScreenChangeObserver& operator=(IPlacementScreenChangeObserver&&) = delete;

    /// Replay a deferred crossing once the screen change has settled.
    virtual void onReplayCrossing(WindowId /*window*/, const QString& /*oldScreenId*/, const QString& /*newScreenId*/)
    {
    }

    /// Deliver settled verdicts from WindowTracking.reportOutputSettle.
    virtual void onSettleVerdicts(const PhosphorProtocol::OutputSettleVerdictList& /*verdicts*/,
                                  const QHash<QString, QString>& /*sources*/)
    {
    }

    /// Called when a screen change settles and no settle report remains in flight.
    virtual void onScreenChangeFinished()
    {
    }
};

/**
 * @brief Host-agnostic screen-change debounce, evacuee tracking, crossing deferral,
 *        and output-settle coordinator over IHost and IPlacementTransport.
 *
 * Uses typed generational handles (WindowId, OutputId) and IHost::scheduleOutputTimer()
 * instead of raw host pointers or QTimer instances.
 */
class PHOSPHORCOMPOSITOR_EXPORT PlacementScreenChangeHandler final : public IHostObserver
{
public:
    /// Predicate deciding whether a window snapshot is managed by placement.
    using WindowFilter = std::function<bool(const WindowSnapshot&)>;

    /// Predicate reporting whether a screen is managed by autotiling or scrolling.
    using ScreenPredicate = std::function<bool(const QString& screenId)>;

    /// Optional readiness gate (for example D-Bus daemon availability).
    using ReadyCheck = std::function<bool()>;

    /// Default debounce interval after an output layout or geometry change, in milliseconds.
    static constexpr int kDefaultDebounceMs = 500;

    PlacementScreenChangeHandler(IHost* host, IPlacementTransport* transport,
                                 IPlacementScreenChangeObserver* observer = nullptr,
                                 int debounceMs = kDefaultDebounceMs);
    ~PlacementScreenChangeHandler() override;

    PlacementScreenChangeHandler(const PlacementScreenChangeHandler&) = delete;
    PlacementScreenChangeHandler& operator=(const PlacementScreenChangeHandler&) = delete;
    PlacementScreenChangeHandler(PlacementScreenChangeHandler&&) = delete;
    PlacementScreenChangeHandler& operator=(PlacementScreenChangeHandler&&) = delete;

    void setObserver(IPlacementScreenChangeObserver* observer) noexcept
    {
        m_observer = observer;
    }

    void setWindowFilter(WindowFilter filter)
    {
        m_windowFilter = std::move(filter);
    }

    void setManagedScreenPredicate(ScreenPredicate predicate)
    {
        m_isManagedScreen = std::move(predicate);
    }

    void setReadyCheck(ReadyCheck check)
    {
        m_readyCheck = std::move(check);
    }

    /// Stop pending debounce timers, invalidate in-flight settle callbacks, and clear transient state.
    void stop();

    /// True while a debounce timer is running or an output-settle report is in flight.
    [[nodiscard]] bool isScreenChangeInProgress() const noexcept
    {
        return m_pendingScreenChange || m_settlesInFlight > 0;
    }

    // ── Host events (IHostObserver) ──

    void onOutputsChanged() override;
    void onWindowClosed(WindowId id) override;
    void onWindowMoveResizeStarted(WindowId id, bool isResize, MoveResizeEdge edges) override;
    void onOutputTimerFired(OutputId outputId, TimerToken token) override;

    /// Begin or extend a debounced screen-geometry / layout change settle window.
    void beginScreenChange(bool layoutChanged = true);

    /// Snapshot live windows currently on @p outputId before the output disappears. Each departure sets the state of a
    /// window again. But when the output comes and goes in one screen change, the state from before that change stays.
    void captureEvacuees(OutputId outputId, const QString& screenId);

    /// Defer a window crossing until the current screen change finishes settling.
    /// Repeated crossings keep the original @p oldScreenId. Calls for a window with an active noteUserOutputMove()
    /// entry do nothing.
    void deferCrossing(WindowId windowId, const QString& oldScreenId);

    [[nodiscard]] bool crossingAwaitsSettle(WindowId windowId) const;

    /// Hold a dragged window's starting screen until its drop verdict arrives.
    void holdDragCrossing(WindowId windowId, const QString& startScreenId);

    [[nodiscard]] QString heldDragStartScreen(WindowId windowId) const;

    /// Settle a held drag crossing via GestureEndDecisions::settleDragCrossing.
    [[nodiscard]] GestureEndDecisions::DragCrossingSettle
    settleDragCrossing(WindowId windowId, GestureEndDecisions::DropAnswer answer, bool trackedByTiling,
                       QString* outStartScreen = nullptr, QString* outLandedScreen = nullptr);

    /// Report a completed user crossing to WindowTracking.reportWindowScreenCrossing
    /// so the engine normalizes screen identifiers and routes the crossing.
    void reportCrossing(WindowId windowId, const QString& oldScreenId, const QString& newScreenId);

    /// Build OutputSettleRow entries comparing current window snapshots against baseline/S0.
    [[nodiscard]] PhosphorProtocol::OutputSettleRowList
    buildSettleRows(QHash<QString, QString>* outSources = nullptr) const;

    /// Drop stored evacuee records (for example on daemon restart).
    void dropEvacueeRecords();

    /// Return whether @p windowId has an unclassified evacuee record for its current physical screen.
    [[nodiscard]] bool holdsUnclassifiedRecord(WindowId windowId) const;

    /// Drop an evacuee record when the engine drops a parked output entry. @p outputScreenId is the id of the screen or
    /// the name of the output, which the settle rows give as its uuid.
    void noteParkDropped(const QString& stableWindowId, const QString& outputScreenId);

    /// Record the pre-order output state of @p windowId before a user output-move order runs during a screen change.
    /// Repeated calls during the same screen change keep the first pre-order state.
    /// buildSettleRows() evaluates @p windowId from this state against the live outputs, and onReplayCrossing() skips
    /// it so the host completes the move after onScreenChangeFinished().
    void noteUserOutputMove(WindowId windowId);

    /// Remove a recorded pre-order output state for @p windowId when a later user order supersedes the move.
    void clearUserOutputMove(WindowId windowId);

    /// Mark @p windowId as touched by a user placement order during the current screen change, so buildSettleRows()
    /// reports kwinOnly as false. While an active noteUserOutputMove() entry exists for @p windowId, its recorded
    /// touched state freezes kwinOnly until clearUserOutputMove() removes that entry.
    void noteUserTouched(WindowId windowId);

    /// Drop a deferred crossing for @p windowId, for example after an engine placement already moved the window.
    void clearDeferredCrossing(WindowId windowId);

private:
    struct BaselineEntry
    {
        OutputId outputId;
        QString screenId;
        QRect frame;
        int maximizeMode = 0;
        bool fullscreen = false;
    };

    struct EvacueeRecord
    {
        QString stableId;
        QString outputName;
        QString screenId;
        QRect frame;
        int maximizeMode = 0;
        bool fullscreen = false;
        bool classified = false;
        std::uint64_t change = 0; ///< the screen change that made the record
    };

    struct PreUserMoveEntry
    {
        OutputId outputId;
        QString screenId;
        QRect frame;
        QVector<QString> desktops;
        int maximizeMode = 0;
        bool fullscreen = false;
        bool touched = false;
    };

    [[nodiscard]] bool isReady() const;
    [[nodiscard]] bool isManagedWindow(const WindowSnapshot& snap) const;
    [[nodiscard]] static int encodeMaximize(WindowStateFlags state) noexcept;
    [[nodiscard]] static QString physicalScreenKey(const QString& screenId);
    void takeBaseline();
    [[nodiscard]] bool armDebounceTimer();
    void cancelDebounceTimer();
    void onDebounceExpired();
    void sendSettleReport();
    void finishScreenChange();

    IHost* m_host = nullptr;
    IPlacementTransport* m_transport = nullptr;
    IPlacementScreenChangeObserver* m_observer = nullptr;
    int m_debounceMs = kDefaultDebounceMs;

    WindowFilter m_windowFilter;
    ScreenPredicate m_isManagedScreen;
    ReadyCheck m_readyCheck;

    TimerToken m_debounceToken;
    bool m_pendingScreenChange = false;
    bool m_layoutChangedInWindow = false;
    int m_settlesInFlight = 0;
    std::uint64_t m_generation = 0;
    std::uint64_t m_change = 0; ///< counts the screen changes, see takeBaseline()
    std::uint64_t m_nextSettleId = 0;

    QHash<WindowId, BaselineEntry> m_baseline;
    QSet<WindowId> m_touchedInDebounce;
    QHash<WindowId, QHash<QString, EvacueeRecord>> m_evacuees; ///< window -> (physicalScreenKey -> record)
    QHash<WindowId, QString> m_deferredCrossings; ///< window -> first oldScreenId
    QHash<WindowId, QVector<std::uint64_t>> m_settleCrossings; ///< window -> in-flight settle ids
    QHash<WindowId, QString> m_heldDragCrossings; ///< window -> drag startScreenId
    QHash<WindowId, PreUserMoveEntry> m_userOutputMoves; ///< window -> state before a user output move
    std::unique_ptr<QObject> m_replyGuard;
};

} // namespace PhosphorCompositor
