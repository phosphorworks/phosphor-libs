// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorCompositor/DecorationManager.h"

#include <QLoggingCategory>
#include <QPointer>
#include <QVarLengthArray>

namespace PhosphorCompositor {

Q_LOGGING_CATEGORY(lcDecoration, "phosphor.compositor.decoration", QtWarningMsg)

DecorationManager::DecorationManager(IHost& host, QObject* parent)
    : QObject(parent)
    , m_host(host)
{
}

// ═══════════════════════════════════════════════════════════════════════════════
// Ownership
// ═══════════════════════════════════════════════════════════════════════════════

void DecorationManager::acquire(const QString& windowId, const Owner& owner, Placement placement)
{
    if (windowId.isEmpty()) {
        return;
    }
    Entry& entry = m_windows[windowId];
    if (entry.owners.isEmpty() && !entry.physicallyHidden) {
        // Re-acquired from an ownerless, un-hidden state (veto-only or
        // intent-only entry): the capability/prior-state snapshot may be
        // stale — KWin rules can change, the user can toggle their own
        // noBorder while we hold no claim — so refresh it for this
        // ownership epoch. While continuously owned (or still physically
        // hidden) the captured priorNoBorder must persist, so the latch
        // holds in those states.
        entry.evaluated = false;
    }
    if (!entry.owners.contains(owner)) {
        entry.owners.append(owner);
    }
    reconcile(windowId, entry, placement);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Bulk operations
// ═══════════════════════════════════════════════════════════════════════════════

void DecorationManager::restoreAll()
{
    // Snapshot the ids needing a physical restore and clear ALL tracking
    // before touching the compositor: setNoBorder and the restored signal
    // can synchronously re-enter the manager, and emitting while iterating
    // m_windows would run on invalidated iterators.
    QVarLengthArray<QString, 16> toRestore;
    toRestore.reserve(m_windows.size());
    for (auto it = m_windows.constBegin(); it != m_windows.constEnd(); ++it) {
        if (it->physicallyHidden && !it->priorNoBorder) {
            toRestore.append(it.key());
        }
    }
    m_windows.clear();
    // Teardown restores synchronously: the daemon/effect is going away and
    // there is no later tick to defer to.
    QPointer<DecorationManager> self(this);
    for (const QString& windowId : std::as_const(toRestore)) {
        if (auto it = m_windows.find(windowId); it != m_windows.end()) {
            if (!it->owners.isEmpty() && !it->vetoed) {
                // A re-entrant acquire (via the restored-signal handlers of
                // earlier loop iterations) re-claimed this window
                // mid-teardown: the new epoch owns its decoration now —
                // leave it hidden. But TRANSFER the physical hide to the
                // new epoch: the re-entrant acquire evaluated against the
                // still-borderless window and latched OUR OLD hide as
                // priorNoBorder, which would make the new epoch's eventual
                // release a silent no-op (a permanently stranded title bar
                // — restoreNow bails on priorNoBorder and nothing else ever
                // calls setNoBorder). Every id in toRestore was eligible
                // and physically hidden by us at hide time, so the patch
                // values are correct (if eligibility flipped since, the
                // release-time setNoBorder(false) self-guards
                // compositor-side — the safer direction than re-creating
                // the strand).
                it->evaluated = true;
                it->eligible = true;
                it->priorNoBorder = false;
                it->physicallyHidden = true;
                continue;
            }
            // VETOED re-entrant entries (with or without owners) fall
            // through to the physical restore: the force-show invariant —
            // pins the decoration VISIBLE — wins over any owner. Reset the
            // stale snapshot the re-entrant acquire may have latched
            // against our old hide (priorNoBorder=true): once the restore
            // below decorates the window, a post-veto owner re-assert must
            // evaluate FRESH and hide it, not mistake it for
            // user-borderless and no-op (which would also strand the
            // owner's eventual release).
            it->evaluated = false;
        }
        if (auto snap = resolveExact(windowId); snap.has_value()) {
            m_host.setNoBorder(snap->id, false);
            Q_EMIT windowDecorationRestored(windowId);
            if (!self) {
                return; // a restored-signal slot destroyed the manager
            }
        }
    }
}

void DecorationManager::forgetWindow(const QString& windowId)
{
    m_windows.remove(windowId);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Window-rule layer
// ═══════════════════════════════════════════════════════════════════════════════

void DecorationManager::setRuleOverride(const QString& windowId, std::optional<bool> ruleValue)
{
    if (windowId.isEmpty()) {
        return;
    }
    if (!ruleValue.has_value()) {
        auto it = m_windows.find(windowId);
        if (it == m_windows.end()) {
            return;
        }
        const bool hadVeto = it->vetoed;
        it->vetoed = false;
        const auto removed = it->owners.removeIf([](const Owner& o) {
            return o.kind == OwnerKind::Rule;
        });
        if (removed > 0) {
            finishRelease(windowId, *it);
        } else if (hadVeto) {
            // Veto lifted with no rule owner: remaining owners re-assert.
            // reconcile here resolves to a hide (owners present) or a
            // no-op (none), so it cannot currently emit windowDecorationRestored
            // — but guard the pruneIfEmpty epilogue against a restored-signal
            // slot destroying the manager anyway, matching the force-show
            // contract so a future change to reconcile's restore branch can't
            // turn this into a UAF.
            QPointer<DecorationManager> self(this);
            reconcile(windowId, *it, Placement::AlreadyPlaced);
            if (!self) {
                return;
            }
            pruneIfEmpty(windowId);
        }
        return;
    }

    Entry& entry = m_windows[windowId];
    if (*ruleValue) {
        entry.vetoed = false;
        // Route the hide through acquire(): it owns the stale-snapshot
        // refresh for a new ownership epoch (an ownerless veto-only entry
        // re-claimed here has the same staleness acquire's epoch refresh
        // exists for — without it a rule hide could later force-decorate a
        // window the user made borderless while we held no claim).
        acquire(windowId, rule(), Placement::AlreadyPlaced);
    } else {
        // Force-show: the veto wins over every owner and pins the decoration
        // visible until the rule changes or goes away.
        entry.vetoed = true;
        entry.owners.removeIf([](const Owner& o) {
            return o.kind == OwnerKind::Rule;
        });
        // reconcile can restore (and emit) here; guard the epilogue against
        // a restored-signal slot destroying the manager — same contract as
        // finishRelease.
        QPointer<DecorationManager> self(this);
        reconcile(windowId, entry, Placement::AlreadyPlaced);
        if (!self) {
            return;
        }
        pruneIfEmpty(windowId);
    }
}

void DecorationManager::clearAllRuleOverrides()
{
    QVarLengthArray<QString, 16> ids;
    ids.reserve(m_windows.size());
    for (auto it = m_windows.constBegin(); it != m_windows.constEnd(); ++it) {
        ids.append(it.key());
    }
    QPointer<DecorationManager> self(this);
    for (const QString& windowId : std::as_const(ids)) {
        setRuleOverride(windowId, std::nullopt);
        if (!self) {
            return; // a restored-signal slot destroyed the manager mid-walk
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// External-reset resync
// ═══════════════════════════════════════════════════════════════════════════════

void DecorationManager::resyncWindow(const QString& windowId)
{
    auto it = m_windows.find(windowId);
    if (it == m_windows.end()) {
        return;
    }
    const bool desired = !it->vetoed && !it->owners.isEmpty();
    if (!desired || !it->physicallyHidden) {
        return;
    }
    auto snap = resolveExact(windowId);
    if (!snap.has_value() || hasState(snap->state, WindowStateFlags::NoBorder)) {
        return; // gone, or still suppressed
    }
    qCDebug(lcDecoration) << "resync: compositor reset noBorder under" << windowId << ", re-hiding";
    hideNow(*snap, Placement::AlreadyPlaced);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Queries
// ═══════════════════════════════════════════════════════════════════════════════

bool DecorationManager::isBorderless(const QString& windowId) const
{
    auto it = m_windows.constFind(windowId);
    return it != m_windows.constEnd() && it->physicallyHidden;
}

bool DecorationManager::isOwned(const QString& windowId) const
{
    auto it = m_windows.constFind(windowId);
    return it != m_windows.constEnd() && !it->owners.isEmpty();
}

bool DecorationManager::isOwnedBy(const QString& windowId, const Owner& owner) const
{
    auto it = m_windows.constFind(windowId);
    return it != m_windows.constEnd() && it->owners.contains(owner);
}

bool DecorationManager::isVetoed(const QString& windowId) const
{
    auto it = m_windows.constFind(windowId);
    return it != m_windows.constEnd() && it->vetoed;
}

// ═══════════════════════════════════════════════════════════════════════════════
// Internals
// ═══════════════════════════════════════════════════════════════════════════════

void DecorationManager::reconcile(const QString& windowId, Entry& entry, Placement placement)
{
    const bool desired = !entry.vetoed && !entry.owners.isEmpty();

    if (desired && !entry.physicallyHidden) {
        auto snap = resolveExact(windowId);
        if (!snap.has_value()) {
            // Intent recorded; the window is gone or not yet resolvable.
            // A later acquire retries while ownership persists.
            return;
        }
        if (!entry.evaluated) {
            const bool eligible = hasState(snap->state, WindowStateFlags::UserCanSetNoBorder);
            const bool priorNoBorder = hasState(snap->state, WindowStateFlags::NoBorder);
            entry.evaluated = true;
            entry.eligible = eligible;
            entry.priorNoBorder = priorNoBorder;
        }
        if (!entry.eligible || entry.priorNoBorder) {
            return;
        }
        // Mark state before the physical toggle so re-entrant host signals see
        // the updated entry and nothing touches `entry` after hideNow.
        entry.physicallyHidden = true;
        hideNow(*snap, placement);
        qCDebug(lcDecoration) << "hid decoration for" << windowId;
        return;
    }

    if (!desired && entry.physicallyHidden) {
        // Veto flipped (or owners vanished through a non-release path):
        // restore now. Re-assert geometry while owners remain — the window
        // is zone-placed and the frame change would leave it overflowing
        // its zone.
        restoreNow(windowId, entry, !entry.owners.isEmpty());
    }
}

void DecorationManager::finishRelease(const QString& windowId, Entry& entry)
{
    if (!entry.owners.isEmpty() || entry.vetoed) {
        // No prune here: the branch condition (owners remain, or vetoed)
        // contradicts the prune predicate, so it could never fire.
        return;
    }
    if (!entry.physicallyHidden) {
        pruneIfEmpty(windowId);
        return;
    }
    // restoreNow emits; guard the epilogue against a restored-signal slot
    // destroying the manager.
    QPointer<DecorationManager> self(this);
    restoreNow(windowId, entry, false);
    if (!self) {
        return;
    }
    pruneIfEmpty(windowId);
}

std::optional<WindowSnapshot> DecorationManager::resolveExact(const QString& windowId) const
{
    if (windowId.isEmpty()) {
        return std::nullopt;
    }
    const WindowId id = m_host.findWindowByStableId(windowId);
    if (!id.isValid()) {
        return std::nullopt;
    }
    auto snap = m_host.windowSnapshot(id);
    if (!snap.has_value() || snap->stableId != windowId) {
        return std::nullopt;
    }
    return snap;
}

void DecorationManager::hideNow(const WindowSnapshot& snap, Placement placement)
{
    if (placement == Placement::AlreadyPlaced) {
        const QRectF target = snap.pendingGeometry.isValid() ? snap.pendingGeometry : snap.frameGeometry;
        m_host.setNoBorder(snap.id, true);
        if (target.isValid()) {
            m_host.applyGeometry(snap.id, target, GeometryApplyFlags::Raw | GeometryApplyFlags::SkipAnimation);
        } else {
            qCWarning(lcDecoration) << "hide: no valid move-resize target to re-assert for" << snap.stableId;
        }
    } else {
        m_host.setNoBorder(snap.id, true);
    }
}

bool DecorationManager::restoreNow(const QString& windowId, Entry& entry, bool reassertGeometry)
{
    entry.physicallyHidden = false;
    if (entry.priorNoBorder) {
        return false; // defensive: we never hid such a window physically
    }
    auto snap = resolveExact(windowId);
    if (!snap.has_value()) {
        return false; // window gone
    }
    if (reassertGeometry) {
        const QRectF target = snap->pendingGeometry.isValid() ? snap->pendingGeometry : snap->frameGeometry;
        m_host.setNoBorder(snap->id, false);
        if (target.isValid()) {
            m_host.applyGeometry(snap->id, target, GeometryApplyFlags::Raw | GeometryApplyFlags::SkipAnimation);
        } else {
            qCWarning(lcDecoration) << "restore: no valid move-resize target to re-assert for" << windowId;
        }
    } else {
        m_host.setNoBorder(snap->id, false);
    }
    qCDebug(lcDecoration) << "restored decoration for" << windowId;
    Q_EMIT windowDecorationRestored(windowId);
    return true;
}

void DecorationManager::pruneIfEmpty(const QString& windowId)
{
    auto it = m_windows.find(windowId);
    if (it == m_windows.end()) {
        return;
    }
    if (it->owners.isEmpty() && !it->vetoed && !it->physicallyHidden) {
        m_windows.erase(it);
    }
}

} // namespace PhosphorCompositor
