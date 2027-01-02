// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

// Internal header: concrete backend declarations. Not installed. Only the
// factory translation unit and the backend .cpp files include this.

#include "PhosphorShortcuts/IBackend.h"

#include <QHash>
#include <QKeySequence>
#include <QSet>
#include <QString>
#include <QVariantMap>

#include <memory>

class QDBusPendingCallWatcher;
class QDBusObjectPath;
class QDBusMessage;

namespace PhosphorShortcuts {

// ─── XDG Desktop Portal GlobalShortcuts ──────────────────────────────────────

class PortalBackend : public IBackend
{
    Q_OBJECT
public:
    explicit PortalBackend(QObject* parent = nullptr);
    ~PortalBackend() override;

    void registerShortcut(const QString& id, const QKeySequence& defaultSeq, const QKeySequence& currentSeq,
                          const QString& description, bool persistent) override;
    void updateShortcut(const QString& id, const QKeySequence& defaultSeq, const QKeySequence& newTrigger) override;
    void unregisterShortcut(const QString& id) override;
    void flush() override;
    std::optional<QStringList> currentTriggers(const QString& id) const override;
    /// False: XDG GlobalShortcuts has no per-id release, so a grab that
    /// reached the compositor stays with the session (see unregisterShortcut).
    bool suspendReleasesGrab() const override
    {
        return false;
    }

private Q_SLOTS:
    // The portal left the bus, came back, or another one took its name.
    void onPortalOwnerChanged(const QString& service, const QString& oldOwner, const QString& newOwner);
    // Unified dispatcher for every org.freedesktop.portal.Request::Response
    // signal from the portal service, regardless of Request path. The trailing
    // QDBusMessage carries the signal path, which tells us whether this
    // Response belongs to our in-flight CreateSession, our in-flight
    // BindShortcuts, or neither (other processes' or already-consumed
    // Responses — dropped). Subscribing with an empty path eliminates the
    // race where the portal fires Response before our QDBusPendingCallWatcher
    // finishes and before we could switch subscriptions to the actual
    // Request path the portal picked.
    void onAnyRequestResponse(uint response, const QVariantMap& results, const QDBusMessage& msg);
    void onActivated(const QDBusObjectPath& sessionHandle, const QString& shortcutId, qulonglong timestamp,
                     const QVariantMap& options);

private:
    struct Wanted
    {
        QKeySequence preferred;
        QString description;
        bool operator==(const Wanted&) const = default;
    };

    // Registers the app id of the program with the portal, and then asks for the
    // session. AGAIN: the portal ended during the last registration.
    void createSession(bool again = false);
    void sendCreateSession(const QString& handleToken);
    void onSessionCreated(QDBusPendingCallWatcher* watcher);
    void sendBindShortcuts();
    // Marks an id for the next request, unless the open one carries its values.
    void queue(const QString& id);
    // The open request ended. Sends the one that waited for it, or emits ready().
    void finishBind();
    // Called from onAnyRequestResponse once the Response has been identified
    // as belonging to the CreateSession / BindShortcuts request by path.
    void handleCreateSessionResponse(uint response, const QVariantMap& results);
    void handleBindShortcutsResponse(uint response, const QVariantMap& results);

    QString m_sessionHandle; // populated once Request::Response delivers session_handle
    // Request paths we're currently expecting Response on. Empty when no such
    // request is open, so the unified slot knows when to drop unknown-path
    // signals.
    QString m_createRequestPath;
    QString m_bindRequestPath;
    // flush() came while the session or a request was still open.
    bool m_flushRequested = false;
    // Latched true if CreateSession failed. flush() then keeps emitting
    // ready() synchronously (with a warning) so consumers don't hang waiting
    // for a signal that will never arrive, while still being able to tell
    // something is wrong from the logs.
    bool m_sessionFailed = false;

    // Every id that the consumer holds, with the values it wants. A request
    // always carries all of them: xdg-desktop-portal-kde forgets each shortcut
    // that a later request leaves out.
    QHash<QString, Wanted> m_wanted;

    // Ids whose values the portal does not have yet. flush() sends a request
    // when there is one.
    QSet<QString> m_pending;

    // Ids the compositor has confirmed bound (BindShortcuts Response success).
    // Used by unregisterShortcut to distinguish "never reached the compositor"
    // (local-only cleanup, no user-visible effect) from "still grabbed
    // compositor-side" (the spec limitation where the key stays routed to us
    // until session close — see unregisterShortcut for the full rationale).
    QSet<QString> m_confirmedBound;

    // What the open BindShortcuts request carries. Its Response moves the ids
    // into m_lastSentPreferred. Empty while no request is open.
    QHash<QString, Wanted> m_openBind;

    // Per-id trigger_description strings from the most recent successful
    // BindShortcuts Response — the compositor's own human-readable statement
    // of what the user actually presses. This is the only read-back the XDG
    // spec offers (no structured key sequences). Absent for ids the
    // compositor never described, and empty for one without a key.
    QHash<QString, QStringList> m_confirmedTriggers;

    // Per-id preferred_trigger that the compositor has successfully
    // acknowledged via a BindShortcuts Response. updateShortcut uses this
    // to short-circuit "rebind with same defaultSeq": Portal's newTrigger
    // argument is ignored (spec limitation), so when defaultSeq hasn't
    // changed since the last confirmed send there is nothing to tell the
    // portal. Without this gate, every user rebind of currentSeq on
    // KGlobalAccel-side would round-trip a useless BindShortcuts RPC on
    // Portal compositors.
    QHash<QString, QKeySequence> m_lastSentPreferred;
};

#ifdef PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL

// ─── KGlobalAccel (KDE Plasma) ───────────────────────────────────────────────

class KGlobalAccelBackend : public IBackend
{
    Q_OBJECT
public:
    explicit KGlobalAccelBackend(QObject* parent = nullptr);
    ~KGlobalAccelBackend() override;

    void registerShortcut(const QString& id, const QKeySequence& defaultSeq, const QKeySequence& currentSeq,
                          const QString& description, bool persistent) override;
    void updateShortcut(const QString& id, const QKeySequence& defaultSeq, const QKeySequence& newTrigger) override;
    void unregisterShortcut(const QString& id) override;
    void suspendShortcut(const QString& id) override;
    void storeShortcut(const QString& id, const QKeySequence& seq) override;
    void forgetShortcut(const QString& id) override;
    std::optional<QStringList> storedShortcutIds() const override;
    void flush() override;
    std::optional<QStringList> currentTriggers(const QString& id) const override;
    bool setForeignShortcuts(const QString& componentName, const QString& actionName,
                             const QList<QKeySequence>& sequences) override;
    std::optional<QList<QKeySequence>> foreignShortcuts(const QString& componentName,
                                                        const QString& actionName) const override;
    std::optional<QKeySequence> takenKey(const QString& id) const override;

private:
    // QAction ownership is an implementation detail of this backend —
    // KGlobalAccel's C++ API demands QAction* values. unregisterShortcut
    // deleteLater's its action; suspendShortcut and the destructor delete
    // theirs synchronously (see suspendShortcut for why).
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif // PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL

} // namespace PhosphorShortcuts
