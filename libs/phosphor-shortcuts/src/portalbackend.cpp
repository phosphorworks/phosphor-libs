// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "backends.h"
#include "portaltrigger.h"
#include "shortcutslogging.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QGuiApplication>
#include <QUuid>

#include <utility>

namespace PhosphorShortcuts::detail {

/// One element (sa{sv}) of the lists that BindShortcuts takes and gives back.
/// QtDBus writes an array only of a registered type. Not in an anonymous
/// namespace: see DBusKeySequence in kglobalaccelbackend.cpp.
struct PortalShortcut
{
    QString id;
    QVariantMap options;
};

inline QDBusArgument& operator<<(QDBusArgument& arg, const PortalShortcut& shortcut)
{
    arg.beginStructure();
    arg << shortcut.id << shortcut.options;
    arg.endStructure();
    return arg;
}

inline const QDBusArgument& operator>>(const QDBusArgument& arg, PortalShortcut& shortcut)
{
    arg.beginStructure();
    arg >> shortcut.id >> shortcut.options;
    arg.endStructure();
    return arg;
}

} // namespace PhosphorShortcuts::detail

namespace PhosphorShortcuts {

namespace {

// D-Bus service / interface / path constants. QStringLiteral so the UTF-16
// data lives in rodata and consumers don't pay a runtime conversion at each
// call site.
const QString kPortalService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kPortalPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString kPortalInterface = QStringLiteral("org.freedesktop.portal.GlobalShortcuts");
const QString kRegistryInterface = QStringLiteral("org.freedesktop.host.portal.Registry");
const QString kRequestInterface = QStringLiteral("org.freedesktop.portal.Request");
const QString kSessionInterface = QStringLiteral("org.freedesktop.portal.Session");
const QString kResponseSignal = QStringLiteral("Response");

// Portal session handles embed a caller-chosen token. Each app using
// GlobalShortcuts needs its own or sessions collide on-bus. Derive from the
// Qt application name (set by QCoreApplication::setApplicationName()) and
// sanitize to match the portal's path-component grammar. Append a UUID for
// each session. A session that a crashed run left behind, or that a backend
// keeps when the portal is replaced, has a path that the portal refuses to
// register again.
QString sessionTokenFromApplication()
{
    QString name = QCoreApplication::applicationName();
    if (name.isEmpty()) {
        name = QStringLiteral("phosphor_shortcuts");
    }
    for (QChar& c : name) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '_';
        if (!ok) {
            c = QLatin1Char('_');
        }
    }
    return name + QLatin1Char('_') + QUuid::createUuid().toString(QUuid::Id128);
}

// Per-Request handle token. Portal constructs the Request object path as
// /org/freedesktop/portal/desktop/request/<sanitised_sender>/<handle_token>,
// so every in-flight Request needs a unique token or Response signals
// collide. QUuid Id128 is 32 hex chars with no dashes — valid D-Bus path
// component.
QString freshHandleToken()
{
    return QStringLiteral("phosphor_") + QUuid::createUuid().toString(QUuid::Id128);
}

QString sanitisedSender(const QDBusConnection& bus)
{
    QString sender = bus.baseService();
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    if (sender.startsWith(QLatin1Char(':'))) {
        sender = sender.mid(1);
    }
    return sender;
}

QString requestPathFor(const QString& sender, const QString& handleToken)
{
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, handleToken);
}

} // namespace

PortalBackend::PortalBackend(QObject* parent)
    : IBackend(parent)
{
    qCInfo(lcPhosphorShortcuts) << "PortalBackend: initializing";
    qDBusRegisterMetaType<detail::PortalShortcut>();
    qDBusRegisterMetaType<QList<detail::PortalShortcut>>();

    // Subscribe ONCE to org.freedesktop.portal.Request::Response for any path
    // on the portal service. The slot filters on QDBusMessage::path() to
    // decide whether this Response is ours. This replaces the earlier
    // per-request connect/disconnect dance, which had a spec-allowed race
    // window: the portal may emit Response as soon as the Request object is
    // created, which can happen before our QDBusPendingCallWatcher::finished
    // callback runs — and if the portal chose a path that differed from our
    // pre-computed one, the pre-subscribe couldn't match and the defensive
    // re-subscribe in onSessionCreated would be too late (signal already
    // dispatched). Subscribing with an empty path side-steps that entirely —
    // any Response on the portal lands in onAnyRequestResponse, and path
    // matching happens in-slot where we know the full Request path.
    const bool connected =
        QDBusConnection::sessionBus().connect(kPortalService, QString(), kRequestInterface, kResponseSignal, this,
                                              SLOT(onAnyRequestResponse(uint, QVariantMap, QDBusMessage)));
    if (!connected) {
        qCWarning(lcPhosphorShortcuts) << "Portal: failed to subscribe to org.freedesktop.portal.Request::Response"
                                       << "— CreateSession and BindShortcuts will time out silently";
        m_sessionFailed = true;
        return;
    }

    // The portal emits Activated on its own path. The session is the first
    // argument. All four arguments of the signal must be named in the SLOT()
    // macro or Qt's D-Bus dispatcher silently drops the connection.
    QDBusConnection::sessionBus().connect(kPortalService, kPortalPath, kPortalInterface, QStringLiteral("Activated"),
                                          this, SLOT(onActivated(QDBusObjectPath, QString, qulonglong, QVariantMap)));

    auto* watcher = new QDBusServiceWatcher(kPortalService, QDBusConnection::sessionBus(),
                                            QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, &PortalBackend::onPortalOwnerChanged);

    createSession();
}

PortalBackend::~PortalBackend()
{
    // Tear down the unified Response subscription so a late portal signal
    // doesn't route into a dead slot. We always connected in the ctor (or
    // latched m_sessionFailed on failure); unconditional disconnect is
    // cheap — Qt silently returns false if there was nothing to remove.
    QDBusConnection::sessionBus().disconnect(kPortalService, QString(), kRequestInterface, kResponseSignal, this,
                                             SLOT(onAnyRequestResponse(uint, QVariantMap, QDBusMessage)));

    if (m_sessionHandle.isEmpty()) {
        return;
    }
    QDBusMessage msg =
        QDBusMessage::createMethodCall(kPortalService, m_sessionHandle, kSessionInterface, QStringLiteral("Close"));
    QDBusConnection::sessionBus().asyncCall(msg);
}

void PortalBackend::onPortalOwnerChanged(const QString& /*service*/, const QString& oldOwner, const QString& newOwner)
{
    if (!oldOwner.isEmpty()) {
        // The session and the open requests went with the portal.
        const bool waited = m_flushRequested || !m_bindRequestPath.isEmpty();
        m_sessionHandle.clear();
        m_createRequestPath.clear();
        m_bindRequestPath.clear();
        m_openBind.clear();
        m_confirmedBound.clear();
        const QStringList described = std::exchange(m_confirmedTriggers, {}).keys();
        m_lastSentPreferred.clear();
        m_flushRequested = false;
        m_sessionFailed = false;
        m_pending = QSet<QString>(m_wanted.keyBegin(), m_wanted.keyEnd());
        // First the answer to the flush() of before: a slot can call flush() again.
        if (waited) {
            Q_EMIT ready();
        }
        for (const QString& id : described) {
            Q_EMIT triggersChanged(id);
        }
    }
    // The next portal gets every shortcut. At the first start, a session is on its way already.
    if (!newOwner.isEmpty() && m_sessionHandle.isEmpty() && m_createRequestPath.isEmpty()) {
        m_sessionFailed = false;
        m_flushRequested = !m_pending.isEmpty();
        createSession();
    }
}

void PortalBackend::registerShortcut(const QString& id, const QKeySequence& defaultSeq, const QKeySequence& currentSeq,
                                     const QString& description, bool persistent)
{
    // Portal: preferred_trigger is advisory and the compositor assigns the
    // actual binding via its own settings UI. Send the compiled-in default
    // as the app's preferred key rather than the consumer's current value —
    // if the user re-binds, they do so compositor-side, not in our config.
    //
    // The persistent flag is irrelevant for this backend: portal-bound
    // shortcuts only live for the duration of the GlobalShortcuts session
    // (see ~PortalBackend), so there is no on-disk leak hazard like the one
    // KGlobalAccelBackend has to defend against.
    Q_UNUSED(currentSeq);
    Q_UNUSED(persistent);
    m_wanted.insert(id, {defaultSeq, description});
    queue(id);
}

void PortalBackend::queue(const QString& id)
{
    // A value that changes and changes back while the request is open needs no
    // second request.
    const auto open = m_openBind.constFind(id);
    if (open != m_openBind.constEnd() && *open == m_wanted.value(id)) {
        m_pending.remove(id);
    } else {
        m_pending.insert(id);
    }
}

void PortalBackend::updateShortcut(const QString& id, const QKeySequence& defaultSeq,
                                   const QKeySequence& /*newTrigger*/)
{
    // Only allow update for ids the Registry has previously passed to
    // registerShortcut — otherwise we'd silently synthesise a registration
    // with an empty description, which is a spec violation.
    const auto wanted = m_wanted.find(id);
    if (wanted == m_wanted.end()) {
        qCWarning(lcPhosphorShortcuts) << "Portal updateShortcut: unknown id" << id
                                       << "— ignoring (call registerShortcut first)";
        return;
    }

    // preferred_trigger is keyed off the compiled-in default in BOTH
    // registerShortcut and updateShortcut for consistency. The XDG spec
    // treats preferred_trigger as advisory — the compositor exposes its own
    // rebinding UI and we cannot override the user's compositor-side choice
    // from the client side. Sending the user's customized currentSeq as
    // preferred_trigger would falsely advertise it as the app's "factory"
    // value. The user-customized key still has effect through KGlobalAccel /
    // any compositor that surfaces preferred_trigger as a default — but
    // that's a behavior the consumer chose by binding both seqs.
    wanted->preferred = defaultSeq;

    // Short-circuit when defaultSeq matches what we last successfully
    // delivered to the compositor: Portal ignores newTrigger, so with
    // defaultSeq unchanged the RPC would carry no new information and only
    // cost a BindShortcuts round-trip. Without this gate every user rebind of
    // currentSeq (which Registry funnels through updateShortcut) would trigger
    // a useless flush. An id that an open request or the next one carries has
    // a value on the way, so the last confirmed one does not count.
    const auto lastIt = m_lastSentPreferred.constFind(id);
    if (!m_pending.contains(id) && !m_openBind.contains(id) && lastIt != m_lastSentPreferred.constEnd()
        && *lastIt == defaultSeq) {
        return;
    }
    queue(id);
}

void PortalBackend::unregisterShortcut(const QString& id)
{
    const bool wasConfirmed = m_confirmedBound.remove(id);
    m_pending.remove(id);
    m_wanted.remove(id);
    m_lastSentPreferred.remove(id);
    m_confirmedTriggers.remove(id);
    // IMPORTANT: the XDG GlobalShortcuts spec has no per-id UnbindShortcuts —
    // and the only sure release path is closing the session, which drops every
    // shortcut. Net effect: once a grab reaches the compositor on a Portal
    // backend, the key stays grabbed by our session, at least until the next
    // request leaves it out (KDE's portal then forgets it, another one may
    // not) and at most until the PortalBackend is destroyed.
    // Registry::unbind() removes the callback + local entry so onActivated
    // drops the signal silently, but the compositor still routes the key to us
    // instead of other apps.
    //
    // Consumers that need genuinely transient grabs on Portal-based
    // compositors should bind the shortcut once for the lifetime of the app
    // and gate activation via a flag inside the callback rather than
    // relying on bind/unbind cycles.
    if (wasConfirmed) {
        qCDebug(lcPhosphorShortcuts) << "PortalBackend::unregisterShortcut: id" << id
                                     << "was already bound compositor-side — the key can stay grabbed by this session"
                                     << "until the portal session closes (XDG GlobalShortcuts has no per-id release).";
    }
}

void PortalBackend::flush()
{
    if (m_sessionFailed) {
        // CreateSession errored earlier. Keep emitting ready() synchronously
        // so consumers that gate UI on ready() don't hang; the warning makes
        // the misconfiguration visible in logs.
        qCWarning(lcPhosphorShortcuts)
            << "Portal flush(): CreateSession failed earlier — grabs will not work on this session";
        Q_EMIT ready();
        return;
    }
    if (m_sessionHandle.isEmpty()) {
        // Defer until the CreateSession Response arrives — ready() fires
        // from there (or from onCreateSessionResponse's error path).
        m_flushRequested = true;
        if (m_createRequestPath.isEmpty()) {
            createSession(); // the portal left the bus: the call starts it again
        }
        return;
    }
    if (!m_bindRequestPath.isEmpty()) {
        // One request at a time: the portal can show a dialog for each. The
        // newest values go out when this one ends, and ready() fires then.
        m_flushRequested = true;
        return;
    }
    if (m_pending.isEmpty()) {
        Q_EMIT ready();
        return;
    }
    sendBindShortcuts();
}

void PortalBackend::finishBind()
{
    m_openBind.clear();
    m_bindRequestPath.clear();
    if (std::exchange(m_flushRequested, false) && !m_pending.isEmpty()) {
        sendBindShortcuts();
        return;
    }
    Q_EMIT ready();
}

void PortalBackend::createSession(bool again)
{
    // Per the XDG Desktop Portal spec, CreateSession returns a Request
    // object handle synchronously; the actual session_handle arrives via
    // the Request::Response signal on that Request's path. The global
    // Response subscription is already wired in the constructor (see
    // onAnyRequestResponse), so we just pre-compute the expected path so
    // the slot can recognize the Response as ours. If the portal ends up
    // choosing a different path format, onSessionCreated will overwrite
    // m_createRequestPath once the async reply lands — but either way,
    // no Response is ever missed because the global subscription has no
    // path filter.
    const QString sender = sanitisedSender(QDBusConnection::sessionBus());
    const QString handleToken = freshHandleToken();
    m_createRequestPath = requestPathFor(sender, handleToken);

    // The portal refuses a session of a program without an app id. It knows the
    // id of a program that a desktop started as an app. Any other program must
    // register its id with each portal process, before its other calls. Qt does
    // so for the first portal only. The portal runs its calls in threads, so
    // CreateSession waits for the answer. An error is normal: the portal has the
    // id already, or it is older than the registry.
    const QString appId = QGuiApplication::desktopFileName();
    if (appId.isEmpty()) {
        sendCreateSession(handleToken);
        return;
    }
    QDBusMessage msg =
        QDBusMessage::createMethodCall(kPortalService, kPortalPath, kRegistryInterface, QStringLiteral("Register"));
    msg.setArguments({appId, QVariantMap{}});
    auto* watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(msg), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, handleToken, again, predicted = m_createRequestPath]() {
                watcher->deleteLater();
                if (watcher->isError()) {
                    qCInfo(lcPhosphorShortcuts) << "Portal Register:" << watcher->error().message();
                }
                if (m_createRequestPath != predicted) {
                    return; // the portal went away
                }
                // The portal can end during the call, and its next process does
                // not have the id.
                if (watcher->error().type() == QDBusError::NoReply && !again) {
                    createSession(true);
                    return;
                }
                sendCreateSession(handleToken);
            });
}

void PortalBackend::sendCreateSession(const QString& handleToken)
{
    QVariantMap options;
    options.insert(QStringLiteral("session_handle_token"), sessionTokenFromApplication());
    options.insert(QStringLiteral("handle_token"), handleToken);

    QDBusMessage msg =
        QDBusMessage::createMethodCall(kPortalService, kPortalPath, kPortalInterface, QStringLiteral("CreateSession"));
    msg.setArguments({QVariant::fromValue(options)});

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, predicted = m_createRequestPath]() {
        if (m_createRequestPath == predicted) {
            onSessionCreated(watcher);
        } else {
            watcher->deleteLater(); // the Response came first, or the portal went away
        }
    });
}

void PortalBackend::onSessionCreated(QDBusPendingCallWatcher* watcher)
{
    // This callback ONLY confirms the portal accepted the CreateSession RPC.
    // The real session_handle arrives later via onAnyRequestResponse.
    watcher->deleteLater();

    QDBusPendingReply<QDBusObjectPath> reply = *watcher;
    if (reply.isError()) {
        qCWarning(lcPhosphorShortcuts) << "Portal CreateSession failed:" << reply.error().message();
        m_createRequestPath.clear();
        m_sessionFailed = true;
        // Consume any pending flush that was waiting on us — the warning in
        // flush() from now on is the consumer-visible signal that something
        // is wrong.
        m_flushRequested = false;
        Q_EMIT ready();
        return;
    }

    // If the portal chose a different Request path than we predicted (some
    // portal backends use a different handle_token → path mapping than the
    // spec's "example" convention), update our expected path so the unified
    // Response dispatcher recognizes the signal as ours. The subscription
    // itself is path-less and needs no changes. In the common case
    // (xdg-desktop-portal-gtk / gnome / kde), the paths match exactly.
    //
    // Race-safety note: if the Response had ALREADY fired before this
    // callback runs (spec-permitted), onAnyRequestResponse would have
    // received it with the actual path, compared it against the stale
    // m_createRequestPath, found no match, and dropped it — we'd hang.
    // But Qt's D-Bus dispatch serializes signals and replies on the same
    // thread in order of arrival on the bus, and the kernel / dbus-daemon
    // delivers the method-reply before any signal that was emitted after
    // the method returned to the bus daemon. In practice the asyncCall
    // reply always arrives before the Response signal for portals that
    // follow the standard flow. If a portal reversed that ordering, it
    // would be a portal bug; the UUID in session_handle_token makes
    // collision retry safe.
    const QString actualRequestPath = reply.value().path();
    if (!actualRequestPath.isEmpty() && actualRequestPath != m_createRequestPath) {
        qCDebug(lcPhosphorShortcuts) << "Portal Request path differs from expected — predicted" << m_createRequestPath
                                     << "got" << actualRequestPath;
        m_createRequestPath = actualRequestPath;
    }
    // Wait for the Response signal; the unified dispatcher will pick it up.
}

void PortalBackend::handleCreateSessionResponse(uint response, const QVariantMap& results)
{
    // Response fires exactly once per Request. Clear the path so the unified
    // dispatcher treats later Responses on the same path as unknown and
    // drops them instead of re-entering this handler.
    m_createRequestPath.clear();

    // response code: 0 = success, 1 = user canceled, 2 = other failure.
    if (response != 0) {
        qCWarning(lcPhosphorShortcuts) << "Portal CreateSession Response: failed with response code" << response;
        m_sessionFailed = true;
        m_flushRequested = false;
        Q_EMIT ready();
        return;
    }

    m_sessionHandle = results.value(QStringLiteral("session_handle")).toString();
    if (m_sessionHandle.isEmpty()) {
        qCWarning(lcPhosphorShortcuts) << "Portal CreateSession Response: success but no session_handle in results"
                                       << results;
        m_sessionFailed = true;
        m_flushRequested = false;
        Q_EMIT ready();
        return;
    }

    qCInfo(lcPhosphorShortcuts) << "Portal GlobalShortcuts session ready:" << m_sessionHandle;

    // Honor the IBackend contract: registerShortcut queues, and only an
    // explicit flush() (which sets m_flushRequested when the session isn't
    // ready yet) may dispatch to the portal. A non-empty m_pending alone
    // must NOT trigger a send here — consumers queuing ids without flushing
    // should not leak out to the portal just because a session became ready.
    // The only caller today is Registry, which always flushes, so this is a
    // contract-cleanliness fix rather than a visible-behavior one.
    if (m_flushRequested) {
        m_flushRequested = false;
        if (m_pending.isEmpty()) {
            Q_EMIT ready();
        } else {
            sendBindShortcuts();
        }
    }
}

void PortalBackend::sendBindShortcuts()
{
    // BindShortcuts(o session, a(sa{sv}) shortcuts, s parent_window, a{sv} options)
    //
    // Each options dict has the keys "description" and "preferred_trigger".
    QList<detail::PortalShortcut> shortcuts;
    shortcuts.reserve(m_wanted.size());
    for (auto it = m_wanted.constBegin(); it != m_wanted.constEnd(); ++it) {
        detail::PortalShortcut shortcut{it.key(), {}};
        if (!it.value().description.isEmpty()) {
            shortcut.options.insert(QStringLiteral("description"), it.value().description);
        }
        if (const QString trigger = portalTrigger(it.value().preferred); !trigger.isEmpty()) {
            shortcut.options.insert(QStringLiteral("preferred_trigger"), trigger);
        } else if (!it.value().preferred.isEmpty()) {
            qCInfo(lcPhosphorShortcuts) << "Portal: the key" << it.value().preferred << "of" << it.key()
                                        << "has no portal form, so the portal gets no preferred key";
        }
        shortcuts.append(std::move(shortcut));
    }

    // BindShortcuts also returns a Request handle. Like CreateSession, the
    // canonical "done" signal is Response on that handle — that's where the
    // compositor delivers the actually-bound shortcut table. Pre-compute
    // the expected Request path so the unified Response dispatcher
    // (onAnyRequestResponse) can recognize the signal as ours; the
    // subscription itself is the global path-less one wired in the
    // constructor, so no per-call connect is needed. No other request is open
    // here (see flush()).
    const QString sender = sanitisedSender(QDBusConnection::sessionBus());
    const QString handleToken = freshHandleToken();
    m_bindRequestPath = requestPathFor(sender, handleToken);

    QVariantMap callOptions;
    callOptions.insert(QStringLiteral("handle_token"), handleToken);

    QDBusMessage msg =
        QDBusMessage::createMethodCall(kPortalService, kPortalPath, kPortalInterface, QStringLiteral("BindShortcuts"));
    msg.setArguments({QVariant::fromValue(QDBusObjectPath(m_sessionHandle)), QVariant::fromValue(shortcuts),
                      QVariant::fromValue(QString()), QVariant::fromValue(callOptions)});

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);

    m_openBind = m_wanted;
    m_pending.clear();

    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, predicted = m_bindRequestPath]() {
        watcher->deleteLater();
        if (m_bindRequestPath != predicted) {
            return; // the Response came first, or the portal went away
        }
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (!reply.isError()) {
            // The Response arrives through onAnyRequestResponse, on the path
            // that the portal chose (see onSessionCreated).
            if (const QString actual = reply.value().path(); !actual.isEmpty()) {
                m_bindRequestPath = actual;
            }
            return;
        }
        qCWarning(lcPhosphorShortcuts) << "Portal BindShortcuts failed:" << reply.error().message();
        // The ids did not reach the portal. They wait for the next flush().
        for (auto it = m_openBind.constBegin(); it != m_openBind.constEnd(); ++it) {
            if (m_wanted.contains(it.key())) {
                m_pending.insert(it.key());
            }
        }
        finishBind();
    });
}

void PortalBackend::handleBindShortcutsResponse(uint response, const QVariantMap& results)
{
    // finishBind() clears the path, so later (duplicate / replayed) Responses
    // on the same Request path are dropped by the unified dispatcher.
    if (response != 0) {
        qCWarning(lcPhosphorShortcuts) << "Portal BindShortcuts Response: failed with response code" << response;
        // Portal rejected the batch. No id goes into m_lastSentPreferred —
        // nothing reached the compositor. The ids do not wait again (unlike
        // the RPC-failure path): the portal acknowledged receipt of the call
        // but refused the contents, and blindly re-queuing would loop.
        // Consumers can re-bind explicitly if they want to retry.
        finishBind();
        return;
    }

    // "shortcuts" (a(sa{sv})) has every bound shortcut. The ids go to
    // m_confirmedBound, so that unregisterShortcut knows a release that leaves
    // a grab. The keys go to m_confirmedTriggers.
    const QVariant shortcutsVar = results.value(QStringLiteral("shortcuts"));
    // Ids whose trigger_description changed this Response. Collected and
    // emitted AFTER the parse loop: a synchronous triggersChanged consumer
    // that mutates backend state (unregisterShortcut) mid-iteration would
    // otherwise invalidate the maps this loop is reading.
    QStringList changedTriggerIds;
    // QtDBus does not check the type while it reads.
    const bool valid = shortcutsVar.metaType() != QMetaType::fromType<QDBusArgument>()
        || shortcutsVar.value<QDBusArgument>().currentSignature() == QLatin1String("a(sa{sv})");
    const auto bound =
        valid ? qdbus_cast<QList<detail::PortalShortcut>>(shortcutsVar) : QList<detail::PortalShortcut>{};
    QSet<QString> described;
    for (const auto& [id, opts] : bound) {
        // Filter against m_wanted: if the id was unregisterShortcut'd
        // between the BindShortcuts call and this Response, it's gone from
        // m_wanted. Reinserting into m_confirmedBound would leak a
        // stale id that no consumer can clean up (only cosmetic — affects
        // the "still grabbed compositor-side" log in unregisterShortcut —
        // but cheap to avoid).
        if (!id.isEmpty() && m_wanted.contains(id)) {
            m_confirmedBound.insert(id);
            // Promote into m_lastSentPreferred using the preferred we
            // actually sent.
            const auto openIt = m_openBind.constFind(id);
            if (openIt != m_openBind.constEnd()) {
                m_lastSentPreferred.insert(id, openIt->preferred);
            }
            // trigger_description is the compositor's human-readable
            // statement of the key(s) it actually assigned — the only
            // read-back the spec offers. Capture it for
            // currentTriggers() and notify on change so binding
            // displays can refresh. A request carries every id, so this
            // also picks up compositor-side rebinds between requests.
            // An empty text says that the shortcut has no key, such as one
            // that the user refused in the dialog of KDE.
            std::optional<QStringList> triggers;
            if (const auto text = opts.constFind(QStringLiteral("trigger_description")); text != opts.constEnd()) {
                triggers = QStringList{text->toString()};
                triggers->removeAll(QString());
                described.insert(id);
            }
            if (triggers != currentTriggers(id)) {
                if (triggers) {
                    m_confirmedTriggers.insert(id, *triggers);
                } else {
                    m_confirmedTriggers.remove(id);
                }
                changedTriggerIds.append(id);
            }
        }
    }
    // The answer has every shortcut, so an older key of another one is not true any more.
    m_confirmedTriggers.removeIf([&](const auto& known) {
        const bool gone = !described.contains(known.key());
        if (gone) {
            changedTriggerIds.append(known.key());
        }
        return gone;
    });
    for (const QString& changedId : std::as_const(changedTriggerIds)) {
        Q_EMIT triggersChanged(changedId);
    }
    qCDebug(lcPhosphorShortcuts) << "Portal BindShortcuts Response: success, results=" << results;
    finishBind();
}

std::optional<QStringList> PortalBackend::currentTriggers(const QString& id) const
{
    // Engaged only for ids that the portal described in its last answer, and
    // empty for one without a key. Without a description, the caller falls back
    // to its stored sequence.
    const auto it = m_confirmedTriggers.constFind(id);
    if (it == m_confirmedTriggers.constEnd()) {
        return std::nullopt;
    }
    return *it;
}

void PortalBackend::onActivated(const QDBusObjectPath& sessionHandle, const QString& shortcutId,
                                qulonglong /*timestamp*/, const QVariantMap& /*options*/)
{
    if (sessionHandle.path() != m_sessionHandle) {
        return; // another session of this process
    }
    if (!m_wanted.contains(shortcutId)) {
        qCDebug(lcPhosphorShortcuts) << "Portal Activated for unknown id" << shortcutId;
        return;
    }
    qCDebug(lcPhosphorShortcuts) << "Portal Activated:" << shortcutId;
    Q_EMIT activated(shortcutId);
}

void PortalBackend::onAnyRequestResponse(uint response, const QVariantMap& results, const QDBusMessage& msg)
{
    // The unified Response dispatcher. One subscription, one slot —
    // de-multiplex by Request path. This replaces the earlier per-request
    // connect/disconnect dance and is robust against the spec-allowed race
    // where the portal emits Response before our async-call reply lands
    // (the subscription is always live, so no Response ever slips past).
    const QString path = msg.path();
    if (!m_createRequestPath.isEmpty() && path == m_createRequestPath) {
        handleCreateSessionResponse(response, results);
        return;
    }
    if (!m_bindRequestPath.isEmpty() && path == m_bindRequestPath) {
        handleBindShortcutsResponse(response, results);
        return;
    }
    // Not a Request we're tracking. Dropping this is the safe default: a
    // portal that replays Responses or a different sender's Request sharing
    // the same path prefix ends up here.
    qCDebug(lcPhosphorShortcuts) << "Portal Response: untracked path" << path << "— dropping";
}

} // namespace PhosphorShortcuts
