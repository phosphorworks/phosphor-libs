// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PlacementHelpers_p.h"

#include <PhosphorCompositor/PlacementScreenChangeHandler.h>

#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/WindowMarshalling.h>

#include <QLoggingCategory>
#include <QPointer>
#include <QStringView>
#include <QVarLengthArray>

#include <algorithm>
#include <tuple>
#include <utility>

namespace PhosphorCompositor {

Q_LOGGING_CATEGORY(lcScreenChange, "phosphor.compositor.screenchange", QtWarningMsg)

namespace {

[[nodiscard]] QStringView physicalScreenKeyView(QStringView screenId) noexcept
{
    if (screenId.isEmpty()) {
        return {};
    }
    const QStringView physical = ::PhosphorIdentity::VirtualScreenId::extractPhysicalIdView(screenId);
    return physical.isEmpty() ? screenId : physical;
}

[[nodiscard]] bool containsView(const QVarLengthArray<QStringView, 8>& list, QStringView target) noexcept
{
    for (const QStringView v : list) {
        if (v == target) {
            return true;
        }
    }
    return false;
}

} // namespace

PlacementScreenChangeHandler::PlacementScreenChangeHandler(IHost* host, IPlacementTransport* transport,
                                                           IPlacementScreenChangeObserver* observer, int debounceMs)
    : m_host(host)
    , m_transport(transport)
    , m_observer(observer)
    , m_debounceMs(debounceMs > 0 ? debounceMs : kDefaultDebounceMs)
    , m_replyGuard(std::make_unique<QObject>())
{
}

PlacementScreenChangeHandler::~PlacementScreenChangeHandler()
{
    cancelDebounceTimer();
}

bool PlacementScreenChangeHandler::isReady() const
{
    if (!m_host || !m_transport) {
        return false;
    }
    return !m_readyCheck || m_readyCheck();
}

bool PlacementScreenChangeHandler::isManagedWindow(const WindowSnapshot& snap) const
{
    if (!snap.isValid() || snap.stableId.isEmpty()) {
        return false;
    }
    if (m_windowFilter) {
        return m_windowFilter(snap);
    }
    return !hasRole(snap.role, WindowRoleFlags::Desktop) && !hasRole(snap.role, WindowRoleFlags::Dock)
        && !hasRole(snap.role, WindowRoleFlags::Popup) && !hasRole(snap.role, WindowRoleFlags::Splash)
        && !hasRole(snap.role, WindowRoleFlags::Special);
}

int PlacementScreenChangeHandler::encodeMaximize(WindowStateFlags state) noexcept
{
    int mode = 0;
    if (hasState(state, WindowStateFlags::MaximizedVertical)) {
        mode |= 1;
    }
    if (hasState(state, WindowStateFlags::MaximizedHorizontal)) {
        mode |= 2;
    }
    return mode;
}

QString PlacementScreenChangeHandler::physicalScreenKey(const QString& screenId)
{
    if (screenId.isEmpty()) {
        return {};
    }
    const QString physical = ::PhosphorIdentity::VirtualScreenId::extractPhysicalId(screenId);
    return physical.isEmpty() ? screenId : physical;
}

void PlacementScreenChangeHandler::stop()
{
    cancelDebounceTimer();
    ++m_generation;
    m_replyGuard = std::make_unique<QObject>();
    m_pendingScreenChange = false;
    m_layoutChangedInWindow = false;
    m_settlesInFlight = 0;
    m_baseline.clear();
    m_touchedInDebounce.clear();
    m_deferredCrossings.clear();
    m_settleCrossings.clear();
    m_heldDragCrossings.clear();
    m_userOutputMoves.clear();
}

void PlacementScreenChangeHandler::onOutputsChanged()
{
    beginScreenChange(/*layoutChanged=*/true);
}

void PlacementScreenChangeHandler::onWindowClosed(WindowId id)
{
    if (!id.isValid()) {
        return;
    }
    m_baseline.remove(id);
    m_touchedInDebounce.remove(id);
    m_evacuees.remove(id);
    m_deferredCrossings.remove(id);
    m_settleCrossings.remove(id);
    m_heldDragCrossings.remove(id);
    m_userOutputMoves.remove(id);
}

void PlacementScreenChangeHandler::onWindowMoveResizeStarted(WindowId id, bool /*isResize*/, MoveResizeEdge /*edges*/)
{
    if (id.isValid() && isScreenChangeInProgress()) {
        m_touchedInDebounce.insert(id);
    }
}

void PlacementScreenChangeHandler::onOutputTimerFired(OutputId /*outputId*/, TimerToken token)
{
    if (!token.isValid() || token != m_debounceToken) {
        return;
    }
    m_debounceToken = {};
    onDebounceExpired();
}

void PlacementScreenChangeHandler::beginScreenChange(bool layoutChanged)
{
    if (!m_host) {
        return;
    }
    if (!m_pendingScreenChange) {
        takeBaseline();
    }
    m_pendingScreenChange = true;
    m_layoutChangedInWindow = m_layoutChangedInWindow || layoutChanged;
    if (!armDebounceTimer()) {
        m_pendingScreenChange = false;
        m_layoutChangedInWindow = false;
        finishScreenChange();
    }
}

void PlacementScreenChangeHandler::captureEvacuees(OutputId outputId, const QString& screenId)
{
    if (!m_host || !outputId.isValid() || screenId.isEmpty()) {
        return;
    }
    const QString physKey = physicalScreenKey(screenId);
    QString outputName;
    if (auto outSnap = m_host->outputSnapshot(outputId); outSnap.has_value()) {
        outputName = outSnap->name;
    }
    // The host tells of the change after the output is gone, so without a running one this belongs to the next.
    const std::uint64_t change = m_pendingScreenChange ? m_change : m_change + 1;

    const QVector<WindowId> order = m_host->stackingOrder();
    QVector<WindowSnapshot> snapshots;
    m_host->fillWindowSnapshots(order, snapshots);

    for (const WindowSnapshot& snap : std::as_const(snapshots)) {
        if (!isManagedWindow(snap)) {
            continue;
        }
        const auto userMoveIt = m_userOutputMoves.constFind(snap.id);
        const bool hasUserMove = userMoveIt != m_userOutputMoves.constEnd();
        if (hasUserMove) {
            const bool matchesUserMove = userMoveIt->outputId == outputId
                || (!userMoveIt->screenId.isEmpty()
                    && physicalScreenKeyView(userMoveIt->screenId) == QStringView(physKey));
            if (!matchesUserMove) {
                continue;
            }
        } else if (snap.outputId != outputId && physicalScreenKeyView(snap.screenId) != QStringView(physKey)) {
            continue;
        }
        // Each departure sets the state again, because the user can have changed the window since the last one. It does
        // not when the compositor and not the user put the window here: this change brought it back, or the window came
        // from another output that went away in this change or in one that no report has told of.
        const auto baseIt = m_baseline.constFind(snap.id);
        const bool touched = hasUserMove ? userMoveIt->touched : m_touchedInDebounce.contains(snap.id);
        const bool isBroughtBack = m_pendingScreenChange && !touched && baseIt != m_baseline.constEnd()
            && physicalScreenKeyView(baseIt->screenId) != QStringView(physKey);
        auto& perScreen = m_evacuees[snap.id];
        const auto old = perScreen.constFind(physKey);
        if (std::ranges::contains(perScreen, change, &EvacueeRecord::change)
            || (isBroughtBack
                && (old != perScreen.constEnd()
                    || std::ranges::contains(perScreen, false, &EvacueeRecord::classified)))) {
            continue;
        }
        EvacueeRecord rec;
        rec.stableId = snap.stableId;
        // An output that is off gives no name.
        rec.outputName = outputName.isEmpty() && old != perScreen.constEnd() ? old->outputName : outputName;
        rec.screenId = physKey;
        rec.frame = hasUserMove ? userMoveIt->frame : snap.frameGeometry.toRect();
        rec.maximizeMode = hasUserMove ? userMoveIt->maximizeMode : encodeMaximize(snap.state);
        rec.fullscreen = hasUserMove ? userMoveIt->fullscreen : hasState(snap.state, WindowStateFlags::Fullscreen);
        rec.change = change;
        perScreen.insert(physKey, std::move(rec));
    }
}

void PlacementScreenChangeHandler::deferCrossing(WindowId windowId, const QString& oldScreenId)
{
    if (!windowId.isValid() || oldScreenId.isEmpty() || m_userOutputMoves.contains(windowId)) {
        return;
    }
    if (!m_deferredCrossings.contains(windowId)) {
        m_deferredCrossings.insert(windowId, oldScreenId);
    }
}

bool PlacementScreenChangeHandler::crossingAwaitsSettle(WindowId windowId) const
{
    if (!windowId.isValid()) {
        return false;
    }
    if (m_deferredCrossings.contains(windowId)) {
        return true;
    }
    const auto it = m_settleCrossings.constFind(windowId);
    return it != m_settleCrossings.constEnd() && !it->isEmpty();
}

void PlacementScreenChangeHandler::holdDragCrossing(WindowId windowId, const QString& startScreenId)
{
    if (!windowId.isValid() || startScreenId.isEmpty()) {
        return;
    }
    if (!m_heldDragCrossings.contains(windowId)) {
        m_heldDragCrossings.insert(windowId, startScreenId);
    }
}

QString PlacementScreenChangeHandler::heldDragStartScreen(WindowId windowId) const
{
    return windowId.isValid() ? m_heldDragCrossings.value(windowId) : QString{};
}

GestureEndDecisions::DragCrossingSettle
PlacementScreenChangeHandler::settleDragCrossing(WindowId windowId, GestureEndDecisions::DropAnswer answer,
                                                 bool trackedByTiling, QString* outStartScreen,
                                                 QString* outLandedScreen)
{
    if (!windowId.isValid() || !m_host) {
        return GestureEndDecisions::DragCrossingSettle::ReKeyOnly;
    }
    const auto it = m_heldDragCrossings.find(windowId);
    if (it == m_heldDragCrossings.end()) {
        return GestureEndDecisions::DragCrossingSettle::ReKeyOnly;
    }
    const QString startScreenId = it.value();
    m_heldDragCrossings.erase(it);

    const auto snap = m_host->windowSnapshot(windowId);
    const QString landedScreenId = snap.has_value() ? snap->screenId : QString{};
    if (outStartScreen) {
        *outStartScreen = startScreenId;
    }
    if (outLandedScreen) {
        *outLandedScreen = landedScreenId;
    }
    if (landedScreenId.isEmpty() || landedScreenId == startScreenId) {
        return GestureEndDecisions::DragCrossingSettle::ReKeyOnly;
    }
    const bool landedManaged = m_isManagedScreen && m_isManagedScreen(landedScreenId);
    return GestureEndDecisions::settleDragCrossing(answer, trackedByTiling, landedManaged);
}

void PlacementScreenChangeHandler::reportCrossing(WindowId windowId, const QString& oldScreenId,
                                                  const QString& newScreenId)
{
    if (!windowId.isValid() || oldScreenId.isEmpty() || newScreenId.isEmpty() || oldScreenId == newScreenId
        || !isReady()) {
        return;
    }
    const auto snap = m_host->windowSnapshot(windowId);
    if (!snap.has_value() || snap->stableId.isEmpty()) {
        return;
    }
    m_transport->callFireAndForget(m_replyGuard.get(), PhosphorProtocol::Service::Interface::WindowTracking,
                                   QStringLiteral("reportWindowScreenCrossing"),
                                   {snap->stableId, oldScreenId, newScreenId}, QStringLiteral("cross-screen move"));
}

PhosphorProtocol::OutputSettleRowList
PlacementScreenChangeHandler::buildSettleRows(QHash<QString, QString>* outSources) const
{
    PhosphorProtocol::OutputSettleRowList rows;
    if (!m_host) {
        return rows;
    }

    const QVector<OutputSnapshot> liveOutputs = m_host->outputs();
    QVarLengthArray<QStringView, 8> connectedPhysicalIds;
    QVarLengthArray<std::pair<OutputId, QString>, 8> outputNames;
    connectedPhysicalIds.reserve(liveOutputs.size());
    outputNames.reserve(liveOutputs.size());
    for (const OutputSnapshot& out : liveOutputs) {
        const QStringView phys = physicalScreenKeyView(out.screenId);
        if (!containsView(connectedPhysicalIds, phys)) {
            connectedPhysicalIds.append(phys);
        }
        outputNames.emplace_back(out.id, out.name);
    }

    const auto outputNameFor = [&](OutputId outId) -> QString {
        for (const auto& entry : outputNames) {
            if (entry.first == outId) {
                return entry.second;
            }
        }
        return {};
    };

    const QVector<WindowId> order = m_host->stackingOrder();
    QVector<WindowSnapshot> snapshots;
    m_host->fillWindowSnapshots(order, snapshots);
    const QString activeActivity = m_host->currentActivity();

    QVarLengthArray<std::pair<OutputId, QString>, 4> desktopCache;
    const auto desktopForOutput = [&](OutputId outId) -> const QString& {
        for (const auto& entry : desktopCache) {
            if (entry.first == outId) {
                return entry.second;
            }
        }
        desktopCache.emplace_back(outId, m_host->currentDesktop(outId));
        return desktopCache.back().second;
    };

    rows.reserve(snapshots.size());
    for (const WindowSnapshot& snap : std::as_const(snapshots)) {
        if (!isManagedWindow(snap)) {
            continue;
        }
        const auto userMoveIt = m_userOutputMoves.constFind(snap.id);
        OutputId effectiveOutputId = snap.outputId;
        QString effectiveScreenId = snap.screenId;
        QRect effectiveGeo =
            snap.pendingGeometry.isValid() ? snap.pendingGeometry.toRect() : snap.frameGeometry.toRect();
        int effectiveMaxMode = encodeMaximize(snap.state);
        bool effectiveFullscreen = hasState(snap.state, WindowStateFlags::Fullscreen);
        bool effectiveKwinOnly = !m_touchedInDebounce.contains(snap.id)
            && !hasAnyState(snap.state, WindowStateFlags::InteractiveMove | WindowStateFlags::InteractiveResize);
        const QVector<QString>* effectiveDesktops = &snap.desktops;
        if (userMoveIt != m_userOutputMoves.constEnd()) {
            effectiveOutputId = userMoveIt->outputId;
            effectiveGeo = userMoveIt->frame;
            effectiveMaxMode = userMoveIt->maximizeMode;
            effectiveFullscreen = userMoveIt->fullscreen;
            effectiveKwinOnly = !userMoveIt->touched;
            effectiveDesktops = &userMoveIt->desktops;
            const OutputSnapshot* matchedOut = nullptr;
            if (userMoveIt->outputId.isValid()) {
                for (const OutputSnapshot& out : liveOutputs) {
                    if (out.id == userMoveIt->outputId) {
                        matchedOut = &out;
                        break;
                    }
                }
            }
            if (!matchedOut && !userMoveIt->screenId.isEmpty()) {
                const QStringView prePhys = physicalScreenKeyView(userMoveIt->screenId);
                for (const OutputSnapshot& out : liveOutputs) {
                    if (physicalScreenKeyView(out.screenId) == prePhys) {
                        matchedOut = &out;
                        break;
                    }
                }
            }
            if (matchedOut) {
                effectiveOutputId = matchedOut->id;
                effectiveScreenId = !userMoveIt->screenId.isEmpty()
                        && physicalScreenKeyView(userMoveIt->screenId) == physicalScreenKeyView(matchedOut->screenId)
                    ? userMoveIt->screenId
                    : matchedOut->screenId;
            } else {
                effectiveScreenId.clear();
            }
        }
        if (effectiveScreenId.isEmpty()) {
            continue;
        }
        const auto baseIt = m_baseline.constFind(snap.id);
        const auto crossIt = m_deferredCrossings.constFind(snap.id);
        const auto evacIt = m_evacuees.constFind(snap.id);

        // A window that was on no output did not leave one that went away.
        const bool screenChanged =
            (baseIt != m_baseline.constEnd() && !baseIt->screenId.isEmpty() && baseIt->screenId != effectiveScreenId)
            || crossIt != m_deferredCrossings.constEnd();
        const bool hasEvac = evacIt != m_evacuees.constEnd() && !evacIt->isEmpty();
        if (!screenChanged && !hasEvac) {
            continue;
        }

        PhosphorProtocol::OutputSettleRow row;
        row.windowId = snap.stableId;
        row.outputUuid = outputNameFor(effectiveOutputId);
        row.screenId = effectiveScreenId;
        if (crossIt != m_deferredCrossings.constEnd()) {
            row.sourceScreenId = crossIt.value();
        } else if (baseIt != m_baseline.constEnd()) {
            row.sourceScreenId = baseIt->screenId;
        } else {
            row.sourceScreenId = effectiveScreenId;
        }
        row.sourceConnected = containsView(connectedPhysicalIds, physicalScreenKeyView(row.sourceScreenId));

        row.x = effectiveGeo.x();
        row.y = effectiveGeo.y();
        row.width = effectiveGeo.width();
        row.height = effectiveGeo.height();

        if (baseIt != m_baseline.constEnd()) {
            row.baseX = baseIt->frame.x();
            row.baseY = baseIt->frame.y();
            row.baseWidth = baseIt->frame.width();
            row.baseHeight = baseIt->frame.height();
        } else {
            row.baseX = effectiveGeo.x();
            row.baseY = effectiveGeo.y();
            row.baseWidth = effectiveGeo.width();
            row.baseHeight = effectiveGeo.height();
        }

        row.maximizeMode = effectiveMaxMode;
        row.fullscreen = effectiveFullscreen;
        row.kwinOnly = effectiveKwinOnly;

        const QString& currentDesk = desktopForOutput(effectiveOutputId);
        const bool onDesk = currentDesk.isEmpty() || hasState(snap.state, WindowStateFlags::OnAllDesktops)
            || effectiveDesktops->isEmpty() || effectiveDesktops->contains(currentDesk);
        const bool onAct = activeActivity.isEmpty() || hasState(snap.state, WindowStateFlags::OnAllActivities)
            || snap.activities.isEmpty() || snap.activities.contains(activeActivity);
        row.placeableNow = !hasState(snap.state, WindowStateFlags::Minimized) && onDesk && onAct;

        if (hasEvac) {
            const QStringView snapPhys = physicalScreenKeyView(effectiveScreenId);
            // The state of the last departure is new to the engine, so it goes first. Then comes the output that the
            // window is on, and last the smallest id, so that the result does not depend on the order in the hash.
            const EvacueeRecord* chosen = nullptr;
            const auto rank = [&](const EvacueeRecord& record) {
                const QStringView screen(record.screenId);
                return std::tuple(record.classified || containsView(connectedPhysicalIds, screen), screen != snapPhys,
                                  record.classified, screen);
            };
            for (const EvacueeRecord& record : *evacIt) {
                if (!chosen || rank(record) < rank(*chosen)) {
                    chosen = &record;
                }
            }
            if (chosen) {
                row.hasS0 = true;
                row.s0Uuid = chosen->outputName;
                row.s0ScreenId = chosen->screenId;
                row.s0MaximizeMode = chosen->maximizeMode;
                row.s0Fullscreen = chosen->fullscreen;
                row.s0X = chosen->frame.x();
                row.s0Y = chosen->frame.y();
                row.s0Width = chosen->frame.width();
                row.s0Height = chosen->frame.height();
                if (row.sourceScreenId.isEmpty()) {
                    // No output was on in between, so the window left the one of the record. The frame from before the
                    // change is on no output either.
                    row.baseX = row.x;
                    row.baseY = row.y;
                    row.baseWidth = row.width;
                    row.baseHeight = row.height;
                    row.sourceScreenId = chosen->screenId;
                    row.sourceConnected = containsView(connectedPhysicalIds, physicalScreenKeyView(row.sourceScreenId));
                }
            }
        }

        if (outSources) {
            outSources->insert(row.windowId, row.sourceScreenId);
        }
        rows.append(std::move(row));
    }
    return rows;
}

void PlacementScreenChangeHandler::dropEvacueeRecords()
{
    m_evacuees.clear();
}

bool PlacementScreenChangeHandler::holdsUnclassifiedRecord(WindowId windowId) const
{
    if (!windowId.isValid() || !m_host) {
        return false;
    }
    const auto it = m_evacuees.constFind(windowId);
    if (it == m_evacuees.constEnd()) {
        return false;
    }
    const auto snap = m_host->windowSnapshot(windowId);
    if (!snap.has_value() || snap->screenId.isEmpty()) {
        return false;
    }
    const auto recIt = it->constFind(detail::nonOwningString(physicalScreenKeyView(snap->screenId)));
    return recIt != it->constEnd() && !recIt->classified;
}

void PlacementScreenChangeHandler::noteParkDropped(const QString& stableWindowId, const QString& outputScreenId)
{
    if (stableWindowId.isEmpty() || outputScreenId.isEmpty()) {
        return;
    }
    const QStringView physKey = physicalScreenKeyView(outputScreenId);
    for (auto it = m_evacuees.begin(); it != m_evacuees.end();) {
        it->removeIf([&](QHash<QString, EvacueeRecord>::iterator entry) {
            return entry->stableId == stableWindowId
                && (QStringView(entry.key()) == physKey || entry->outputName == outputScreenId);
        });
        if (it->isEmpty()) {
            it = m_evacuees.erase(it);
        } else {
            ++it;
        }
    }
}

void PlacementScreenChangeHandler::noteUserOutputMove(WindowId windowId)
{
    if (!windowId.isValid() || !m_host || !isScreenChangeInProgress() || m_userOutputMoves.contains(windowId)) {
        return;
    }
    const auto snap = m_host->windowSnapshot(windowId);
    if (!snap.has_value()) {
        return;
    }
    PreUserMoveEntry entry;
    entry.outputId = snap->outputId;
    entry.screenId = snap->screenId;
    entry.frame = snap->pendingGeometry.isValid() ? snap->pendingGeometry.toRect() : snap->frameGeometry.toRect();
    entry.desktops = snap->desktops;
    entry.maximizeMode = encodeMaximize(snap->state);
    entry.fullscreen = hasState(snap->state, WindowStateFlags::Fullscreen);
    entry.touched = m_touchedInDebounce.contains(windowId)
        || hasAnyState(snap->state, WindowStateFlags::InteractiveMove | WindowStateFlags::InteractiveResize);
    m_userOutputMoves.insert(windowId, std::move(entry));
}

void PlacementScreenChangeHandler::clearUserOutputMove(WindowId windowId)
{
    if (windowId.isValid()) {
        m_userOutputMoves.remove(windowId);
    }
}

void PlacementScreenChangeHandler::noteUserTouched(WindowId windowId)
{
    if (windowId.isValid() && isScreenChangeInProgress()) {
        m_touchedInDebounce.insert(windowId);
    }
}

void PlacementScreenChangeHandler::clearDeferredCrossing(WindowId windowId)
{
    if (windowId.isValid()) {
        m_deferredCrossings.remove(windowId);
        m_settleCrossings.remove(windowId);
    }
}

void PlacementScreenChangeHandler::takeBaseline()
{
    ++m_change;
    const QHash<WindowId, BaselineEntry> priorBaseline = std::move(m_baseline);
    m_baseline.clear();
    m_touchedInDebounce.clear();
    if (!m_host) {
        return;
    }
    const QVector<WindowId> order = m_host->stackingOrder();
    QVector<WindowSnapshot> snapshots;
    m_host->fillWindowSnapshots(order, snapshots);
    for (const WindowSnapshot& snap : std::as_const(snapshots)) {
        if (!isManagedWindow(snap)) {
            continue;
        }
        if (const auto userMoveIt = m_userOutputMoves.constFind(snap.id); userMoveIt != m_userOutputMoves.constEnd()) {
            if (const auto priorIt = priorBaseline.constFind(snap.id); priorIt != priorBaseline.constEnd()) {
                m_baseline.insert(snap.id, *priorIt);
            } else {
                BaselineEntry entry;
                entry.outputId = userMoveIt->outputId;
                entry.screenId = userMoveIt->screenId;
                entry.frame = userMoveIt->frame;
                entry.maximizeMode = userMoveIt->maximizeMode;
                entry.fullscreen = userMoveIt->fullscreen;
                m_baseline.insert(snap.id, std::move(entry));
            }
            continue;
        }
        BaselineEntry entry;
        entry.outputId = snap.outputId;
        entry.screenId = snap.screenId;
        entry.frame = snap.frameGeometry.toRect();
        entry.maximizeMode = encodeMaximize(snap.state);
        entry.fullscreen = hasState(snap.state, WindowStateFlags::Fullscreen);
        m_baseline.insert(snap.id, std::move(entry));
    }
}

bool PlacementScreenChangeHandler::armDebounceTimer()
{
    cancelDebounceTimer();
    if (!m_host) {
        return false;
    }
    const QVector<OutputSnapshot> outs = m_host->outputs();
    for (const OutputSnapshot& out : outs) {
        const TimerToken token = m_host->scheduleOutputTimer(out.id, m_debounceMs);
        if (token.isValid()) {
            m_debounceToken = token;
            return true;
        }
    }
    return false;
}

void PlacementScreenChangeHandler::cancelDebounceTimer()
{
    if (m_host && m_debounceToken.isValid()) {
        m_host->cancelOutputTimer(m_debounceToken);
    }
    m_debounceToken = {};
}

void PlacementScreenChangeHandler::onDebounceExpired()
{
    m_pendingScreenChange = false;
    const bool hadLayout = m_layoutChangedInWindow;
    m_layoutChangedInWindow = false;

    if (hadLayout || !m_deferredCrossings.isEmpty()) {
        sendSettleReport();
    } else {
        finishScreenChange();
    }
}

void PlacementScreenChangeHandler::sendSettleReport()
{
    QHash<QString, QString> sources;
    const PhosphorProtocol::OutputSettleRowList rows = buildSettleRows(&sources);
    if (rows.isEmpty() || !isReady()) {
        finishScreenChange();
        return;
    }

    const std::uint64_t settleId = ++m_nextSettleId;
    QHash<WindowId, QString> crossings = std::move(m_deferredCrossings);
    m_deferredCrossings.clear();
    for (auto it = crossings.constBegin(); it != crossings.constEnd(); ++it) {
        m_settleCrossings[it.key()].append(settleId);
    }

    const std::uint64_t expectedGen = m_generation;
    const std::uint64_t reportedChange = m_change;
    ++m_settlesInFlight;
    m_transport->callAsync(m_replyGuard.get(), PhosphorProtocol::Service::Interface::WindowTracking,
                           QStringLiteral("reportOutputSettle"), {QVariant::fromValue(rows)},
                           [this, expectedGen, reportedChange, settleId, crossings = std::move(crossings),
                            sources = std::move(sources)](const TransportReply& reply) {
                               if (m_generation != expectedGen) {
                                   return;
                               }
                               if (m_settlesInFlight > 0) {
                                   --m_settlesInFlight;
                               }
                               QSet<WindowId> liveCrossings;
                               liveCrossings.reserve(crossings.size());
                               for (auto it = crossings.constBegin(); it != crossings.constEnd(); ++it) {
                                   auto scIt = m_settleCrossings.find(it.key());
                                   if (scIt != m_settleCrossings.end() && scIt->removeOne(settleId)) {
                                       liveCrossings.insert(it.key());
                                       if (scIt->isEmpty()) {
                                           m_settleCrossings.erase(scIt);
                                       }
                                   }
                               }

                               PhosphorProtocol::OutputSettleVerdictList validVerdicts;
                               QSet<QString> handledByVerdict;
                               QSet<QString> pruneConnectedForWindow;
                               if (reply.ok) {
                                   const auto rawVerdicts = reply.argAt<PhosphorProtocol::OutputSettleVerdictList>(0);
                                   validVerdicts.reserve(rawVerdicts.size());
                                   for (const auto& v : rawVerdicts) {
                                       if (const QString err = v.validationError(); !err.isEmpty()) {
                                           qCWarning(lcScreenChange) << "Ignoring invalid settle verdict:" << err;
                                           continue;
                                       }
                                       validVerdicts.append(v);
                                       if (v.verdict == PhosphorProtocol::OutputSettleVerdict::Readopt
                                           || v.verdict == PhosphorProtocol::OutputSettleVerdict::EvacueeFloat
                                           || v.verdict == PhosphorProtocol::OutputSettleVerdict::Reassert) {
                                           handledByVerdict.insert(v.windowId);
                                       }
                                       if (v.verdict == PhosphorProtocol::OutputSettleVerdict::Readopt
                                           || v.verdict == PhosphorProtocol::OutputSettleVerdict::Reassert
                                           || v.verdict == PhosphorProtocol::OutputSettleVerdict::UserMove) {
                                           pruneConnectedForWindow.insert(v.windowId);
                                       }
                                   }

                                   QVector<OutputSnapshot> liveOutputs;
                                   QVarLengthArray<QStringView, 8> connectedPhysicalIds;
                                   if (m_host) {
                                       liveOutputs = m_host->outputs();
                                       connectedPhysicalIds.reserve(liveOutputs.size());
                                       for (const OutputSnapshot& out : std::as_const(liveOutputs)) {
                                           const QStringView phys = physicalScreenKeyView(out.screenId);
                                           if (!containsView(connectedPhysicalIds, phys)) {
                                               connectedPhysicalIds.append(phys);
                                           }
                                       }
                                   }

                                   for (auto winIt = m_evacuees.begin(); winIt != m_evacuees.end();) {
                                       auto& perScreen = winIt.value();
                                       for (auto recIt = perScreen.begin(); recIt != perScreen.end();) {
                                           if (recIt->change > reportedChange) {
                                               // The output went away again after the report.
                                               ++recIt;
                                               continue;
                                           }
                                           if (pruneConnectedForWindow.contains(recIt->stableId)
                                               && containsView(connectedPhysicalIds, QStringView(recIt.key()))) {
                                               recIt = perScreen.erase(recIt);
                                               continue;
                                           }
                                           if (sources.contains(recIt->stableId)) {
                                               recIt->classified = true;
                                           }
                                           ++recIt;
                                       }
                                       if (perScreen.isEmpty()) {
                                           winIt = m_evacuees.erase(winIt);
                                       } else {
                                           ++winIt;
                                       }
                                   }
                               }

                               const QPointer<QObject> alive(m_replyGuard.get());
                               if (m_observer && !validVerdicts.isEmpty()) {
                                   m_observer->onSettleVerdicts(validVerdicts, sources);
                                   if (alive.isNull() || m_generation != expectedGen) {
                                       return;
                                   }
                               }

                               if (m_host && m_observer) {
                                   for (auto it = crossings.constBegin(); it != crossings.constEnd(); ++it) {
                                       if (alive.isNull() || m_generation != expectedGen || !m_host || !m_observer) {
                                           return;
                                       }
                                       if (!liveCrossings.contains(it.key()) || m_userOutputMoves.contains(it.key())) {
                                           continue;
                                       }
                                       const auto snap = m_host->windowSnapshot(it.key());
                                       if (!snap.has_value() || handledByVerdict.contains(snap->stableId)) {
                                           continue;
                                       }
                                       if (!snap->screenId.isEmpty() && snap->screenId != it.value()) {
                                           m_observer->onReplayCrossing(it.key(), it.value(), snap->screenId);
                                       }
                                   }
                               }

                               if (!alive.isNull() && m_generation == expectedGen) {
                                   finishScreenChange();
                               }
                           });
}

void PlacementScreenChangeHandler::finishScreenChange()
{
    if (isScreenChangeInProgress()) {
        return;
    }

    const QHash<WindowId, QString> crossings = std::move(m_deferredCrossings);
    m_deferredCrossings.clear();
    m_baseline.clear();
    m_touchedInDebounce.clear();
    QSet<WindowId> userMovedWindows;
    userMovedWindows.reserve(m_userOutputMoves.size());
    for (auto it = m_userOutputMoves.constBegin(); it != m_userOutputMoves.constEnd(); ++it) {
        userMovedWindows.insert(it.key());
    }
    if (!m_host || !m_host->outputs().isEmpty()) {
        m_userOutputMoves.clear();
    }

    const std::uint64_t expectedGen = m_generation;
    const QPointer<QObject> alive(m_replyGuard.get());

    if (m_host && m_observer && !crossings.isEmpty()) {
        for (auto it = crossings.constBegin(); it != crossings.constEnd(); ++it) {
            if (alive.isNull() || m_generation != expectedGen || !m_host || !m_observer) {
                return;
            }
            if (userMovedWindows.contains(it.key())) {
                continue;
            }
            const auto snap = m_host->windowSnapshot(it.key());
            if (snap.has_value() && !snap->screenId.isEmpty() && snap->screenId != it.value()) {
                m_observer->onReplayCrossing(it.key(), it.value(), snap->screenId);
            }
        }
    }

    if (!alive.isNull() && m_generation == expectedGen && !isScreenChangeInProgress() && m_observer) {
        m_observer->onScreenChangeFinished();
    }
}

} // namespace PhosphorCompositor
