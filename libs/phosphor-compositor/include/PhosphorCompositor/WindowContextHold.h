// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QList>
#include <QtGlobal>

#include <optional>

// Why one edit to a window's desktop or activity set waits (EE). KWin re-desks
// a window whose output changes (finishInteractiveOutputChange), and the edit
// can arrive before the move that caused it has settled: mid-drag, before a
// size-changing Move to Screen is acked, while the crossing waits for a
// screen-change settle, or when PhosphorCompositor re-desks the window at a crossing
// of its own (reDeskOnCrossing) before the crossing body has run, or between the two
// legs of PhosphorCompositor' own workspace move. A held edit pushes the context the window had and runs
// once at the release, after the crossing notice, so no daemon reconcile carries
// the window into a context nobody is looking at mid-move. Kept free of KWin
// types so it is unit-testable on its own; CompositorEffect::holdContextEdit
// reads the inputs off the window.
namespace PhosphorCompositor::WindowContextHold {

/// One bit per condition; a hold stands until every bit it gathered is released.
enum Reason : quint8 {
    DragSubject = 1, ///< the drag's subject, until its drop's outcome is applied
    OutputInFlight = 2, ///< KWin moved it to an output the client has not committed to yet
    SettlePending = 4, ///< its crossing waits for the screen-change settle
    EngineCrossing = 8, ///< PhosphorCompositor re-desked it at its own crossing, until the crossing body ran
    /// PhosphorCompositor' own workspace move, until both of its legs ran. The output
    /// leg's KWin re-desk (finishInteractiveOutputChange) is an intermediate
    /// set the desktop leg replaces at once, so the edit runs on the final one.
    WorkspaceMove = 16,
};

struct Inputs
{
    bool dragLatched = false; ///< a drag subject whose drop is not settled yet
    bool outputInFlight = false; ///< moveResizeOutput() differs from output()
    /// In view on its COMMITTED output by the pre-edit stamp, on both axes.
    bool inViewByStamp = false;
    bool crossingAwaitsSettle = false; ///< ScreenChangeHandler::crossingAwaitsSettle
};

/// The reasons an edit made now would be held for (0: run it at once).
inline quint8 reasonsFor(const Inputs& in)
{
    quint8 reasons = 0;
    if (in.dragLatched) {
        reasons |= DragSubject;
    }
    // A visible window is held until KWin commits the move (F650). One already
    // hidden when the move began is not: an off-desktop client never acks a
    // grow, so nothing but the deadline would release it (F711, F687).
    if (in.outputInFlight && in.inViewByStamp) {
        reasons |= OutputInFlight;
    }
    if (in.crossingAwaitsSettle) {
        reasons |= SettlePending;
    }
    return reasons;
}

/// The desktop set PhosphorCompositor' own move to another output gives the window,
/// the arithmetic of KWin's Move to Screen (Window::finishInteractiveOutputChange):
/// the desktop the source output showed is swapped for the one the destination
/// shows. Nothing when the set stays: a window that was hidden on its source
/// (F693), one on the desktop a placement routed it to (F719), one already on
/// the destination's desktop, and one on every desktop (the empty set).
template<typename Desktop>
std::optional<QList<Desktop>> reDeskOnCrossing(const QList<Desktop>& current, const Desktop& source,
                                               const Desktop& destination, bool visibleOnSource, bool pinned)
{
    if (!visibleOnSource || pinned || current.isEmpty() || current.contains(destination)) {
        return std::nullopt;
    }
    QList<Desktop> swapped = current;
    swapped.removeOne(source);
    swapped.append(destination);
    return swapped;
}

} // namespace PhosphorCompositor::WindowContextHold
