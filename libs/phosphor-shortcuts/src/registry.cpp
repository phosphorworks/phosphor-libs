// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorShortcuts/Registry.h"

#include "PhosphorShortcuts/IBackend.h"
#include "shortcutslogging.h"

#include <algorithm>

namespace PhosphorShortcuts {

Registry::Registry(IBackend* backend, QObject* parent)
    : QObject(parent)
    , m_backend(backend)
{
    // A null backend yields a permanently-broken registry; flag it loudly in
    // both debug and release builds so misuse doesn't hide behind silent
    // flush short-circuits.
    Q_ASSERT_X(backend, "PhosphorShortcuts::Registry", "backend must not be null");
    if (!backend) {
        qCCritical(lcPhosphorShortcuts)
            << "Registry constructed with null backend — all bind/flush calls will be silently dropped";
        return;
    }

    connect(backend, &IBackend::activated, this, &Registry::onBackendActivated);
    connect(backend, &IBackend::ready, this, &Registry::onBackendReady);
    // Queued: a backend can report during a register or update call while
    // flush() walks m_dirtyIndices. A direct slot that binds or unbinds would
    // mutate the storage vectors during that walk.
    connect(
        backend, &IBackend::triggersChanged, this,
        [this](const QString& id) {
            // Filter to ids we own — a shared backend may carry other
            // consumers' entries, and forwarding those would make consumers
            // re-query ids they never bound. Checked at delivery, so an id
            // unbound since the report is dropped too.
            if (m_indexById.contains(id)) {
                Q_EMIT triggersChanged(id);
            }
        },
        Qt::QueuedConnection);
}

Registry::~Registry() = default;

void Registry::markDirty(qsizetype idx)
{
    if (m_sync[idx].dirtyPos < 0) {
        m_sync[idx].dirtyPos = m_dirtyIndices.size();
        m_dirtyIndices.append(idx);
    }
}

void Registry::removeDirty(qsizetype idx)
{
    const qsizetype dpos = m_sync[idx].dirtyPos;
    if (dpos < 0) {
        return;
    }
    const qsizetype dlast = m_dirtyIndices.size() - 1;
    if (dpos != dlast) {
        const qsizetype movedEntry = m_dirtyIndices[dlast];
        m_dirtyIndices[dpos] = movedEntry;
        m_sync[movedEntry].dirtyPos = dpos;
    }
    m_dirtyIndices.pop_back();
    m_sync[idx].dirtyPos = -1;
}

void Registry::invalidateBindingsCache()
{
    m_allBindingsCacheValid = false;
    m_persistentBindingsCacheValid = false;
}

void Registry::bind(const QString& id, const QKeySequence& defaultSeq, const QString& description,
                    std::function<void()> callback, bool persistent)
{
    const auto it = m_indexById.constFind(id);
    if (it == m_indexById.constEnd()) {
        const qsizetype idx = m_bindings.size();
        Binding binding;
        binding.id = id;
        binding.defaultSeq = defaultSeq;
        binding.currentSeq = defaultSeq;
        binding.description = description;
        SyncState sync;
        sync.flags = static_cast<quint8>(FlagLastSentPersistent | FlagActive | (persistent ? FlagPersistent : 0));
        // lastSent* stay empty; flush() compares against the binding's current
        // values to decide what to send. A bind() with an empty default stays
        // out of the backend (see flush()) until a later rebind() supplies a
        // non-empty sequence — that closes the stale-grab hazard from
        // discussion #155 at the bind entry point.
        m_bindings.append(std::move(binding));
        m_callbacks.append(std::move(callback));
        m_sync.append(std::move(sync));
        m_indexById.insert(id, idx);
        markDirty(idx);
        invalidateBindingsCache();
        return;
    }

    // Update in place but preserve currentSeq so a prior rebind (e.g. from
    // the user's config) is not clobbered when consumers re-apply compiled-in
    // defaults via bind() for a hot-reload. Description is stored but only
    // propagated to the backend on the next registerShortcut call (it's not
    // carried by updateShortcut); callers that rely on live description edits
    // should unbind + bind.
    const qsizetype idx = it.value();
    m_bindings[idx].defaultSeq = defaultSeq;
    m_bindings[idx].description = description;
    if (persistent) {
        m_sync[idx].flags |= FlagPersistent;
    } else {
        m_sync[idx].flags &= static_cast<quint8>(~FlagPersistent);
    }
    markDirty(idx);
    invalidateBindingsCache();
    // Replace the callback after all storage and cache invariants are updated,
    // so a displaced callback destructor cannot observe half-updated state.
    std::function<void()> displacedCallback = std::move(m_callbacks[idx]);
    m_callbacks[idx] = std::move(callback);
}

bool Registry::setForeignShortcuts(const QString& componentName, const QString& actionName,
                                   const QList<QKeySequence>& sequences)
{
    return m_backend ? m_backend->setForeignShortcuts(componentName, actionName, sequences) : false;
}

std::optional<QList<QKeySequence>> Registry::foreignShortcuts(const QString& componentName,
                                                              const QString& actionName) const
{
    // A gone backend is a failed read, not an unbound action — nullopt, so a
    // caller about to steal the chord stops instead of clearing blind.
    return m_backend ? m_backend->foreignShortcuts(componentName, actionName) : std::nullopt;
}

void Registry::rebind(const QString& id, const QKeySequence& seq)
{
    const auto it = m_indexById.constFind(id);
    if (it == m_indexById.constEnd()) {
        qCWarning(lcPhosphorShortcuts) << "rebind(): unknown shortcut id" << id;
        return;
    }
    const qsizetype idx = it.value();
    Binding& binding = m_bindings[idx];
    SyncState& sync = m_sync[idx];

    if (seq.isEmpty()) {
        // Clearing a shortcut must release the grab (an empty sequence left
        // registered is the pre-library stale-Wayland-grab hazard from
        // discussion #155) but must NOT forget the entry. Consumers rebind by
        // id on every settings change (ShortcutManager::rebindAll walks its
        // own table), so an evaporated entry turned every later rebind for
        // the id into a warning no-op — a cleared shortcut could never be
        // re-enabled until process restart (discussion #809). Drop the
        // backend registration here, keep the entry, and reset the sent-state
        // so a later non-empty rebind() re-registers through flush().
        if (binding.currentSeq.isEmpty()) {
            return;
        }
        const QString removedId = id;
        const bool wasRegistered = (sync.flags & FlagRegistered) != 0;
        const bool shouldUnregister = wasRegistered && m_backend;
        binding.currentSeq = QKeySequence();
        if (!shouldUnregister && (sync.flags & FlagSettled) != 0) {
            // Nothing registered to unregister, but the platform may still
            // keep the record of a chord this entry held before it was parked.
            // Left alone, a later registration would autoload that old chord.
            sync.flags |= FlagStorePending;
        }
        // Reset the full sent-state to match a fresh SyncState. The backend
        // has forgotten this id, so every lastSent field says nothing was sent.
        sync.flags &= static_cast<quint8>(~FlagRegistered);
        sync.lastSentDefault = QKeySequence();
        sync.lastSentCurrent = QKeySequence();
        // FlagLastSentPersistent matches the fresh SyncState default (true).
        sync.flags |= FlagLastSentPersistent;
        markDirty(idx);
        invalidateBindingsCache();
        // Notify the backend last, after all local state and caches are
        // updated, so a re-entrant backend cannot dangle references or see
        // stale flags.
        if (shouldUnregister) {
            // Destructive on KGlobalAccel (removeAllShortcuts deletes the
            // record), so nothing is left for a later revival to autoload.
            m_backend->unregisterShortcut(removedId);
        }
        return;
    }
    if (binding.currentSeq == seq) {
        return;
    }
    binding.currentSeq = seq;
    if ((sync.flags & FlagRegistered) == 0 && (sync.flags & FlagSettled) != 0) {
        // A real change while the backend holds no registration (parked, or
        // cleared earlier).
        sync.flags |= FlagStorePending;
    }
    markDirty(idx);
    invalidateBindingsCache();
}

void Registry::setActive(const QString& id, bool active)
{
    const auto it = m_indexById.constFind(id);
    if (it == m_indexById.constEnd()) {
        qCWarning(lcPhosphorShortcuts) << "setActive(): unknown shortcut id" << id;
        return;
    }
    const qsizetype idx = it.value();
    const bool wasActive = (m_sync[idx].flags & FlagActive) != 0;
    if (wasActive == active) {
        return;
    }
    if (active) {
        m_sync[idx].flags |= FlagActive;
    } else {
        m_sync[idx].flags &= static_cast<quint8>(~FlagActive);
    }
    markDirty(idx);
}

bool Registry::isActive(const QString& id) const
{
    const auto it = m_indexById.constFind(id);
    return it != m_indexById.constEnd() && (m_sync.at(it.value()).flags & FlagActive) != 0;
}

void Registry::unbind(const QString& id)
{
    const auto it = m_indexById.find(id);
    if (it == m_indexById.end()) {
        return;
    }
    const QString removedId = id;
    const qsizetype idx = it.value();
    // Move the removed callback out before swap-and-pop so its destructor runs
    // only after all parallel arrays, indices, and caches are consistent.
    std::function<void()> removedCallback = std::move(m_callbacks[idx]);
    m_indexById.erase(it);
    removeDirty(idx);

    const qsizetype last = m_bindings.size() - 1;
    if (idx != last) {
        m_bindings[idx] = std::move(m_bindings[last]);
        m_callbacks[idx] = std::move(m_callbacks[last]);
        m_sync[idx] = std::move(m_sync[last]);
        m_indexById[m_bindings[idx].id] = idx;
        if (m_sync[idx].dirtyPos >= 0) {
            m_dirtyIndices[m_sync[idx].dirtyPos] = idx;
        }
    }
    m_bindings.pop_back();
    m_callbacks.pop_back();
    m_sync.pop_back();
    invalidateBindingsCache();

    if (m_backend) {
        m_backend->unregisterShortcut(removedId);
    }
}

void Registry::purge(const QString& id)
{
    if (m_indexById.contains(id)) {
        unbind(id);
        return;
    }
    if (m_backend) {
        m_backend->forgetShortcut(id);
    }
}

std::optional<QStringList> Registry::storedShortcutIds() const
{
    return m_backend ? m_backend->storedShortcutIds() : std::nullopt;
}

void Registry::flush()
{
    if (!m_backend) {
        // Backend died after Registry construction (it's a QPointer). Without
        // a backend we can't honor any flush; warn so the misuse is visible
        // in production logs instead of silently dropping every grab.
        qCWarning(lcPhosphorShortcuts)
            << "Registry::flush(): backend is gone — entries will not reach any backend until a new Registry is built";
        return;
    }

    if (!m_dirtyIndices.isEmpty()) {
        const bool registersUnbound = m_backend->registersUnboundIds();
        for (const qsizetype idx : std::as_const(m_dirtyIndices)) {
            const Binding& binding = m_bindings.at(idx);
            SyncState& sync = m_sync[idx];
            sync.dirtyPos = -1;
            // Marked before anything else so a rebind() arriving from now on is
            // known to be a change, not the consumer's initial config.
            sync.flags |= FlagSettled;
            if ((sync.flags & FlagActive) == 0) {
                // Parked by setActive(). Release the grab through the
                // non-destructive path so the platform keeps whatever the user
                // customized, and reset the sent-state so reviving the entry
                // re-registers it from scratch with the stored binding.
                if ((sync.flags & FlagRegistered) != 0) {
                    m_backend->suspendShortcut(binding.id);
                    // A rebind() in the same batch as the park never reached the
                    // backend (registered entries are updated only on the active
                    // arm below), so the record still holds the old chord.
                    // Writing it through after the suspend keeps the new chord
                    // without grabbing it.
                    if (sync.lastSentCurrent != binding.currentSeq) {
                        sync.flags |= FlagStorePending;
                    }
                    sync.flags &= static_cast<quint8>(~FlagRegistered);
                    sync.lastSentDefault = QKeySequence();
                    sync.lastSentCurrent = QKeySequence();
                    sync.flags |= FlagLastSentPersistent;
                }
                if ((sync.flags & FlagStorePending) != 0) {
                    m_backend->storeShortcut(binding.id, binding.currentSeq);
                    sync.flags &= static_cast<quint8>(~FlagStorePending);
                }
                continue;
            }
            if (binding.currentSeq.isEmpty() && !registersUnbound) {
                // Don't ask the backend to grab nothing — skips the stale-grab
                // hazard on KGlobalAccel. Entry stays in the registry (so a
                // later rebind() to a non-empty seq will register it) and we
                // don't mark it sent because nothing has been sent. A record the
                // entry left behind while parked is deleted, so a later
                // registration cannot autoload it.
                if ((sync.flags & FlagStorePending) != 0) {
                    m_backend->storeShortcut(binding.id, QKeySequence());
                    sync.flags &= static_cast<quint8>(~FlagStorePending);
                }
                continue;
            }

            const bool registered = (sync.flags & FlagRegistered) != 0;
            const bool persistent = (sync.flags & FlagPersistent) != 0;
            const bool lastSentPersistent = (sync.flags & FlagLastSentPersistent) != 0;
            const bool needsRegister =
                !registered || sync.lastSentDefault != binding.defaultSeq || lastSentPersistent != persistent;
            if (needsRegister) {
                // First flush for this id, the compiled-in default changed, OR
                // the persistent flag flipped since the last send.
                if ((sync.flags & FlagStorePending) != 0) {
                    // The sequence moved while nothing was registered. Write it
                    // into the platform's record FIRST: registration autoloads
                    // that record, and would otherwise hand back the old chord.
                    m_backend->storeShortcut(binding.id, binding.currentSeq);
                    sync.flags &= static_cast<quint8>(~FlagStorePending);
                }
                m_backend->registerShortcut(binding.id, binding.defaultSeq, binding.currentSeq, binding.description,
                                            persistent);
                sync.flags |= FlagRegistered;
                sync.lastSentDefault = binding.defaultSeq;
                sync.lastSentCurrent = binding.currentSeq;
                if (persistent) {
                    sync.flags |= FlagLastSentPersistent;
                } else {
                    sync.flags &= static_cast<quint8>(~FlagLastSentPersistent);
                }
            } else if (sync.lastSentCurrent != binding.currentSeq) {
                m_backend->updateShortcut(binding.id, binding.defaultSeq, binding.currentSeq);
                sync.lastSentCurrent = binding.currentSeq;
            }
        }
        // resize(0) preserves allocated capacity so steady-state rebind + flush
        // cycles reuse the dirty-index buffer without heap churn.
        m_dirtyIndices.resize(0);
    }

    m_backend->flush();
}

QKeySequence Registry::shortcut(const QString& id) const
{
    const auto it = m_indexById.constFind(id);
    if (it == m_indexById.constEnd()) {
        return {};
    }
    return m_bindings.at(it.value()).currentSeq;
}

QStringList Registry::effectiveTriggers(const QString& id) const
{
    const auto it = m_indexById.constFind(id);
    if (it == m_indexById.constEnd()) {
        return {};
    }
    const qsizetype idx = it.value();
    if ((m_sync.at(idx).flags & FlagActive) == 0) {
        // Parked by setActive(): no key reaches this entry, so there is
        // nothing for the user to press. Reporting the stored sequence would
        // advertise a chord that does nothing.
        return {};
    }
    if (m_backend) {
        // Engaged optional is authoritative EVEN WHEN EMPTY: an empty
        // report means the user cleared the binding out-of-process, and
        // falling back to our stored sequence would display a key that no
        // longer fires. Only a disengaged optional ("cannot report") falls
        // through to the stored value.
        if (const std::optional<QStringList> fromBackend = m_backend->currentTriggers(id)) {
            return *fromBackend;
        }
    }
    // Backend can't report (Portal before a described Response, DBusTrigger,
    // or backend gone) — our own current sequence is the best available
    // answer.
    const QKeySequence& currentSeq = m_bindings.at(idx).currentSeq;
    if (currentSeq.isEmpty()) {
        return {};
    }
    return {currentSeq.toString(QKeySequence::PortableText)};
}

QVector<Registry::Binding> Registry::bindings(bool persistentOnly) const
{
    if (!persistentOnly) {
        if (!m_allBindingsCacheValid) {
            m_allBindingsCache = m_bindings;
            std::sort(m_allBindingsCache.begin(), m_allBindingsCache.end(), [](const Binding& a, const Binding& b) {
                return a.id < b.id;
            });
            m_allBindingsCacheValid = true;
        }
        return m_allBindingsCache;
    }

    if (!m_persistentBindingsCacheValid) {
        m_persistentBindingsCache.clear();
        m_persistentBindingsCache.reserve(m_bindings.size());
        const qsizetype count = m_bindings.size();
        for (qsizetype i = 0; i < count; ++i) {
            if ((m_sync.at(i).flags & FlagPersistent) != 0) {
                m_persistentBindingsCache.push_back(m_bindings.at(i));
            }
        }
        std::sort(m_persistentBindingsCache.begin(), m_persistentBindingsCache.end(),
                  [](const Binding& a, const Binding& b) {
                      return a.id < b.id;
                  });
        m_persistentBindingsCacheValid = true;
    }
    return m_persistentBindingsCache;
}

void Registry::onBackendActivated(QString id)
{
    // Guard against callbacks that destroy the Registry before we emit
    // triggered(). Q_EMIT on a dangling `this` is UB; a QPointer-based
    // check here is cheap and standard Qt hygiene.
    QPointer<Registry> guard(this);

    // Copy the callback to a stack local before invoking. A live callback can
    // re-enter this Registry and mutate storage. For example, a dismiss action
    // unbinds its own id, and a picker binds navigation ids that reallocate
    // the vectors. Invoking in place would destroy or relocate the callback.
    std::function<void()> callback;
    {
        const auto it = m_indexById.constFind(id);
        if (it != m_indexById.constEnd()) {
            callback = m_callbacks.at(it.value());
        }
    }
    if (callback) {
        callback();
    }
    if (!guard) {
        return;
    }
    Q_EMIT triggered(id);
}

void Registry::onBackendReady()
{
    Q_EMIT ready();
}

} // namespace PhosphorShortcuts
