// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "xdgactivation_internal.h"

#include "qpa/xdg_activation_protocol.h"

#include <QByteArrayView>
#include <QObject>
#include <QStringDecoder>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <utility>

Q_LOGGING_CATEGORY(lcXdgActivation, "phosphorwayland.xdgactivation")

namespace PhosphorWayland {

namespace {

using PendingToken = ActivationState::PendingToken;
using PendingList = ActivationState::PendingList;

constexpr uint32_t kMaxActivationVersion = 1;
// Tokens are short opaque strings, such as a UUID. This bound only refuses a
// misbehaving compositor's text.
constexpr std::size_t kMaxTokenLength = 1024;
// An application ID is a desktop file ID, at most 255 bytes as a file name.
// A longer one names no application, and a few KiB of it do not fit in one
// Wayland message.
constexpr qsizetype kMaxAppIdLength = 255;

/// Whether @p text has a control character (C0, DEL or C1).
bool hasControl(QStringView text)
{
    return std::any_of(text.begin(), text.end(), [](QChar c) {
        return c.category() == QChar::Other_Control;
    });
}

/// Call `changed` when support differs from what it last said. It can
/// destroy the owner of @p state, so callers call this last.
void report(ActivationState& state)
{
    const bool now = activationSupported(state);
    if (now == state.reportedSupport) {
        return;
    }
    state.reportedSupport = now;
    if (state.changed) {
        state.changed(state.changedData, now);
    }
}

void destroyTokenProxy(PendingToken& entry)
{
    if (!entry.token) {
        return;
    }
    wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(entry.token), nullptr);
    xdg_activation_token_v1_destroy(entry.token);
    entry.token = nullptr;
}

/// Take the open requests off the connection. The caller finishes them with
/// finishEmpty() once the state is consistent again, because a continuation
/// can run there.
[[nodiscard]] PendingList takePending(ActivationState& state, ActivationLeave how)
{
    PendingList open = std::exchange(state.pending, {});
    for (const auto& entry : open) {
        switch (how) {
        case ActivationLeave::AbandonReplaced:
            if (entry->token) {
                wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(entry->token), nullptr);
            }
            entry->token = nullptr;
            break;
        case ActivationLeave::AbandonClosed:
            entry->token = nullptr;
            break;
        case ActivationLeave::DestroyAndFlush:
        case ActivationLeave::Destroy:
            destroyTokenProxy(*entry);
            break;
        }
    }
    return open;
}

void finishEmpty(PendingList& open)
{
    for (const auto& entry : open) {
        entry->promise.addResult(QString());
        entry->promise.finish();
    }
    open.clear();
}

/// Leave the connection: drop the manager and the registry as @p how says.
void release(ActivationState& state, ActivationLeave how)
{
    switch (how) {
    case ActivationLeave::DestroyAndFlush:
    case ActivationLeave::Destroy:
        if (state.manager) {
            xdg_activation_v1_destroy(state.manager);
        }
        if (state.registry && state.ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(state.registry), nullptr);
            wl_registry_destroy(state.registry);
        }
        if (state.display && how == ActivationLeave::DestroyAndFlush) {
            wl_display_flush(state.display);
        }
        break;
    case ActivationLeave::AbandonReplaced:
        if (state.registry && state.ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(state.registry), nullptr);
        }
        break;
    case ActivationLeave::AbandonClosed:
        break;
    }
    state.manager = nullptr;
    state.managerName = 0;
    state.registry = nullptr;
    state.ownsRegistry = false;
    state.display = nullptr;
    state.advertised.clear();
}

/// Bind the first advertised global, if any. Nothing is bound yet.
void bindAdvertised(ActivationState& state)
{
    if (!state.registry || state.advertised.empty()) {
        return;
    }
    const ActivationState::Advertised global = state.advertised.front();
    const uint32_t bindVersion = std::min(global.version, kMaxActivationVersion);
    state.manager = static_cast<struct xdg_activation_v1*>(
        wl_registry_bind(state.registry, global.name, &xdg_activation_v1_interface, bindVersion));
    if (!state.manager) {
        qCWarning(lcXdgActivation) << "Failed to bind xdg_activation_v1";
        return;
    }
    state.managerName = global.name;
    qCDebug(lcXdgActivation).nospace() << "Bound xdg_activation_v1 v" << bindVersion;
}

/// A global that @p registry announced. Binds the first xdg_activation_v1.
void addGlobal(ActivationState& state, struct wl_registry* registry, uint32_t name, const char* interface,
               uint32_t version)
{
    if (!state.display || !interface || version == 0 || std::strcmp(interface, xdg_activation_v1_interface.name) != 0) {
        return;
    }
    state.advertised.push_back({name, version});
    if (state.manager) {
        return;
    }
    if (!state.ownsRegistry) {
        state.registry = registry;
    }
    bindAdvertised(state);
    wl_display_flush(state.display);
    if (!state.reconnecting) {
        report(state);
    }
}

void removeGlobal(ActivationState& state, uint32_t name)
{
    std::erase_if(state.advertised, [name](const ActivationState::Advertised& global) {
        return global.name == name;
    });
    if (!state.manager || name != state.managerName) {
        return;
    }
    qCDebug(lcXdgActivation) << "xdg_activation_v1 global removed";
    // The open token objects stay valid without their manager (the protocol
    // says its child objects are unaffected), so they still finish with the
    // compositor's answer or at teardown.
    xdg_activation_v1_destroy(state.manager);
    state.manager = nullptr;
    state.managerName = 0;
    bindAdvertised(state);
    wl_display_flush(state.display);
    report(state);
}

/// Qt left the state's connection for a new one. The open requests wait for
/// activationConnected(), and nothing goes to the old connection.
void leaveReplacedConnection(ActivationState& state)
{
    qCDebug(lcXdgActivation) << "Qt left a broken connection. Binding again on the next one";
    PendingList open = takePending(state, ActivationLeave::AbandonReplaced);
    for (auto& entry : open) {
        state.replaced.push_back(std::move(entry));
    }
    release(state, ActivationLeave::AbandonReplaced);
    state.reconnecting = true;
}

/// The caller canceled the future of @p entry: the request ends without an
/// answer, and its token object goes.
void cancel(ActivationState& state, PendingToken* entry)
{
    const auto it = std::find_if(state.pending.begin(), state.pending.end(), [entry](const auto& candidate) {
        return candidate.get() == entry;
    });
    if (it == state.pending.end()) {
        return;
    }
    std::unique_ptr<PendingToken> done = std::move(*it);
    state.pending.erase(it);
    destroyTokenProxy(*done);
    if (state.display) {
        wl_display_flush(state.display);
    }
    done->promise.finish();
    // The watcher emitted the signal that runs this.
    done->watcher.release()->deleteLater();
}

/// The token as the caller gets it. The compositor's text goes on to another
/// program, so a token that is too long, is not valid UTF-8 or has control
/// characters is refused as an empty token.
QString acceptedToken(const char* token)
{
    if (!token) {
        return {};
    }
    const std::size_t length = std::strlen(token);
    if (length > kMaxTokenLength) {
        qCWarning(lcXdgActivation) << "Refused an activation token of" << length << "bytes";
        return {};
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString text = decoder(QByteArrayView(token, static_cast<qsizetype>(length)));
    if (decoder.hasError()) {
        qCWarning(lcXdgActivation) << "Refused an activation token that is not valid UTF-8";
        return {};
    }
    if (hasControl(text)) {
        qCWarning(lcXdgActivation) << "Refused an activation token with a control character";
        return {};
    }
    return text;
}

// ── listeners ──────────────────────────────────────────────────────────────

void handleGlobal(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
    if (auto* state = static_cast<ActivationState*>(data)) {
        addGlobal(*state, registry, name, interface, version);
    }
}

void handleGlobalRemove(void* data, struct wl_registry*, uint32_t name)
{
    if (auto* state = static_cast<ActivationState*>(data)) {
        removeGlobal(*state, name);
    }
}

void handleDone(void* data, struct xdg_activation_token_v1*, const char* token)
{
    auto* entry = static_cast<PendingToken*>(data);
    if (!entry || !entry->owner) {
        return;
    }
    ActivationState& state = *entry->owner;
    const auto it = std::find_if(state.pending.begin(), state.pending.end(), [entry](const auto& candidate) {
        return candidate.get() == entry;
    });
    if (it == state.pending.end()) {
        return;
    }
    // Out of the list before the promise finishes: a continuation may run
    // here, and ask for the next token or destroy the owner.
    std::unique_ptr<PendingToken> done = std::move(*it);
    state.pending.erase(it);
    destroyTokenProxy(*done);
    wl_display_flush(state.display);
    done->promise.addResult(acceptedToken(token));
    done->promise.finish();
}

constexpr struct wl_registry_listener s_registryListener = {
    .global = &handleGlobal,
    .global_remove = &handleGlobalRemove,
};

constexpr struct xdg_activation_token_v1_listener s_tokenListener = {
    .done = &handleDone,
};

} // namespace

bool activationSupported(const ActivationState& state)
{
    return state.manager != nullptr;
}

void attachActivation(ActivationState& state, struct wl_display* display)
{
    state.display = display;
    if (!display) {
        qCDebug(lcXdgActivation) << "No Wayland display. XdgActivation stays inert";
        return;
    }
    state.registry = wl_display_get_registry(display);
    if (!state.registry) {
        qCWarning(lcXdgActivation) << "Failed to get the wl_registry for XdgActivation";
        state.display = nullptr;
        return;
    }
    state.ownsRegistry = true;
    wl_registry_add_listener(state.registry, &s_registryListener, &state);
    wl_display_flush(display);
}

QFuture<QString> sendActivationRequest(ActivationState& state, const QString& appId, struct wl_surface* surface,
                                       struct wl_seat* seat, uint32_t serial)
{
    auto entry = std::make_unique<PendingToken>();
    entry->owner = &state;
    entry->token = xdg_activation_v1_get_activation_token(state.manager);
    if (!entry->token) {
        qCWarning(lcXdgActivation) << "Failed to create an xdg_activation_token_v1";
        return QtFuture::makeReadyValueFuture(QString());
    }
    xdg_activation_token_v1_add_listener(entry->token, &s_tokenListener, entry.get());
    if (seat) {
        xdg_activation_token_v1_set_serial(entry->token, serial, seat);
    }
    if (!appId.isEmpty()) {
        const QByteArray utf8 = appId.toUtf8();
        if (utf8.size() > kMaxAppIdLength || hasControl(appId)) {
            qCWarning(lcXdgActivation) << "Sent no app ID: an application ID has" << kMaxAppIdLength
                                       << "bytes or fewer and no control characters, and this one has" << utf8.size()
                                       << "bytes";
        } else {
            xdg_activation_token_v1_set_app_id(entry->token, utf8.constData());
        }
    }
    if (surface) {
        xdg_activation_token_v1_set_surface(entry->token, surface);
    }
    xdg_activation_token_v1_commit(entry->token);
    wl_display_flush(state.display);

    entry->promise.start();
    QFuture<QString> future = entry->promise.future();
    entry->watcher = std::make_unique<QFutureWatcher<QString>>();
    PendingToken* const watched = entry.get();
    ActivationState* const owner = &state;
    QObject::connect(entry->watcher.get(), &QFutureWatcher<QString>::canceled, state.context, [owner, watched] {
        cancel(*owner, watched);
    });
    entry->watcher->setFuture(future);
    state.pending.push_back(std::move(entry));
    return future;
}

void rebindActivation(ActivationState& state, struct wl_display* display, ActivationLeave how)
{
    PendingList open = takePending(state, how);
    release(state, how);
    attachActivation(state, display);
    // report() can destroy the owner, and finishEmpty() touches only the
    // requests taken off the state.
    report(state);
    finishEmpty(open);
}

void teardownActivation(ActivationState& state, ActivationLeave how)
{
    PendingList open = takePending(state, how);
    release(state, how);
    PendingList left = std::exchange(state.replaced, {});
    finishEmpty(open);
    finishEmpty(left);
}

void activationGlobalAdded(ActivationState& state, struct wl_display* currentDisplay, struct wl_registry* registry,
                           uint32_t name, const char* interface, uint32_t version)
{
    // Qt makes a new connection when it reconnects to a restarted compositor,
    // and announces its globals before connected().
    if (state.display != currentDisplay) {
        if (state.display) {
            leaveReplacedConnection(state);
        }
        state.display = currentDisplay;
    }
    addGlobal(state, registry, name, interface, version);
}

void activationGlobalRemoved(ActivationState& state, uint32_t name)
{
    if (!state.display) {
        return;
    }
    if (wl_display_get_error(state.display) != 0) {
        // Qt reconnects: it removes every global of the broken connection,
        // and never reads that connection again.
        leaveReplacedConnection(state);
        return;
    }
    removeGlobal(state, name);
}

void activationConnected(ActivationState& state)
{
    state.reconnecting = false;
    PendingList left = std::exchange(state.replaced, {});
    // report() can destroy the owner, and finishEmpty() touches only the
    // requests taken off the state.
    report(state);
    finishEmpty(left);
}

void activationDisplayClosed(ActivationState& state)
{
    state.reconnecting = false;
    PendingList open = takePending(state, ActivationLeave::AbandonClosed);
    release(state, ActivationLeave::AbandonClosed);
    PendingList left = std::exchange(state.replaced, {});
    report(state);
    finishEmpty(open);
    finishEmpty(left);
}

} // namespace PhosphorWayland
