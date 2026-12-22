// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QObject>

#include <chrono>
#include <cstdint>
#include <memory>

struct wl_display;

namespace PhosphorWayland {

class PHOSPHORWAYLAND_EXPORT IdleNotifier : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool idle READ isIdle NOTIFY idleChanged)
    Q_PROPERTY(bool inputOnly READ isInputOnly WRITE setInputOnly NOTIFY inputOnlyChanged)

public:
    explicit IdleNotifier(QObject* parent = nullptr);

    /// Connect to an explicit Wayland display (null stays inert). Intended for
    /// tests and callers that own a `wl_display` directly.
    explicit IdleNotifier(struct wl_display* display, QObject* parent);

    ~IdleNotifier() override;

    void setTimeout(std::chrono::milliseconds timeout);
    std::chrono::milliseconds timeout() const;

    /// Request input-only idle notifications (ext_idle_notifier_v1 v2
    /// `get_input_idle_notification`), which ignore idle inhibitors and track
    /// user input alone. Falls back to v1 `get_idle_notification` when the
    /// compositor only advertises v1. Default is false.
    void setInputOnly(bool inputOnly);
    [[nodiscard]] bool isInputOnly() const;

    bool isIdle() const;

    /// Negotiated `ext_idle_notifier_v1` protocol version on this notifier's
    /// connection (0 when unavailable, 1 for v1, 2 for v2).
    [[nodiscard]] uint32_t boundVersion() const;

    /// True when this notifier's bound `ext_idle_notifier_v1` supports v2
    /// `get_input_idle_notification`.
    [[nodiscard]] bool isInputOnlySupported() const;

    static bool isSupported();

    /// Negotiated `ext_idle_notifier_v1` protocol version on the session QPA
    /// integration (0 when unavailable, 1 for v1, 2 for v2).
    [[nodiscard]] static uint32_t protocolVersion();

    /// Whether an ext-idle-notification object is actually ARMED right now.
    ///
    /// Distinct from isSupported(), and the difference is the whole point: the compositor
    /// can advertise the protocol while arming still fails, because arming needs a seat and
    /// the seat's input devices may not have been advertised yet (a daemon that starts
    /// before the compositor finishes bringing the seat up). Arming then silently does
    /// nothing, isSupported() keeps saying true, and idle detection is dead for the session
    /// with one warning to show for it. A caller that wants to retry has to be able to ask.
    [[nodiscard]] bool isArmed() const;

Q_SIGNALS:
    void timeoutChanged();
    void idleChanged();
    void idled();
    void resumed();
    void inputOnlyChanged();

private:
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
