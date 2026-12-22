// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/IdleNotifier.h>
#include "qpa/layershellintegration.h"
#include "qpa/idle_notify_protocol.h"

#include <QLoggingCategory>
#include <QPointer>
// Private Qt Wayland: no public API gives Qt's QWaylandDisplay and its seats.
#include <QtWaylandClient/private/qwaylanddisplay_p.h>
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <limits>

Q_LOGGING_CATEGORY(lcIdleNotifier, "phosphorwayland.idlenotifier")

namespace PhosphorWayland {

namespace {

constexpr uint32_t kMaxIdleNotifierVersion = 2;

void destroySeat(struct wl_seat* seat, uint32_t version)
{
    if (!seat) {
        return;
    }
#ifdef WL_SEAT_RELEASE_SINCE_VERSION
    if (version >= WL_SEAT_RELEASE_SINCE_VERSION) {
        wl_seat_release(seat);
        return;
    }
#else
    Q_UNUSED(version)
#endif
    wl_seat_destroy(seat);
}

} // namespace

class IdleNotifier::Private
{
public:
    IdleNotifier* owner = nullptr;
    std::chrono::milliseconds timeout{0};
    bool idle = false;
    bool inputOnly = false;
    uint64_t armGeneration = 0;
    uint64_t timeoutGeneration = 0;
    uint64_t inputOnlyGeneration = 0;
    struct ext_idle_notification_v1* notification = nullptr;

    // Optional explicit wl_display binding (used by IdleNotifier(wl_display*, QObject*)).
    bool useExplicitDisplay = false;
    struct wl_display* explicitDisplay = nullptr;
    struct wl_registry* explicitRegistry = nullptr;
    struct ext_idle_notifier_v1* explicitNotifier = nullptr;
    uint32_t explicitNotifierName = 0;
    uint32_t explicitNotifierVersion = 0;
    struct wl_seat* explicitSeat = nullptr;
    uint32_t explicitSeatName = 0;
    uint32_t explicitSeatVersion = 0;

    static void handleGlobal(void* data, struct wl_registry* registry, uint32_t name, const char* interface,
                             uint32_t version)
    {
        auto* self = static_cast<Private*>(data);
        if (!self || !interface || version == 0) {
            return;
        }
        if (std::strcmp(interface, ext_idle_notifier_v1_interface.name) == 0) {
            if (self->explicitNotifier) {
                return;
            }
            const uint32_t bindVersion = std::min(version, kMaxIdleNotifierVersion);
            self->explicitNotifier = static_cast<struct ext_idle_notifier_v1*>(
                wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, bindVersion));
            if (self->explicitNotifier) {
                self->explicitNotifierName = name;
                self->explicitNotifierVersion = bindVersion;
                qCDebug(lcIdleNotifier).nospace() << "Bound ext_idle_notifier_v1 v" << bindVersion;
            }
        } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
            if (self->explicitSeat) {
                return;
            }
#ifdef WL_SEAT_RELEASE_SINCE_VERSION
            constexpr uint32_t kMaxSeatVersion = WL_SEAT_RELEASE_SINCE_VERSION;
#else
            constexpr uint32_t kMaxSeatVersion = 1;
#endif
            const uint32_t bindVersion = std::min(version, kMaxSeatVersion);
            self->explicitSeat =
                static_cast<struct wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, bindVersion));
            if (self->explicitSeat) {
                self->explicitSeatName = name;
                self->explicitSeatVersion = bindVersion;
            }
        }
    }

    static void handleGlobalRemove(void* data, struct wl_registry*, uint32_t name)
    {
        auto* self = static_cast<Private*>(data);
        if (!self || name == 0) {
            return;
        }
        const bool notifierRemoved = self->explicitNotifier && name == self->explicitNotifierName;
        const bool seatRemoved = self->explicitSeat && name == self->explicitSeatName;
        if (!notifierRemoved && !seatRemoved) {
            return;
        }
        ++self->armGeneration;
        if (self->notification) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(self->notification), nullptr);
            ext_idle_notification_v1_destroy(self->notification);
            self->notification = nullptr;
        }
        if (notifierRemoved) {
            ext_idle_notifier_v1_destroy(self->explicitNotifier);
            self->explicitNotifier = nullptr;
            self->explicitNotifierName = 0;
            self->explicitNotifierVersion = 0;
        }
        if (seatRemoved) {
            destroySeat(self->explicitSeat, self->explicitSeatVersion);
            self->explicitSeat = nullptr;
            self->explicitSeatName = 0;
            self->explicitSeatVersion = 0;
        }
        self->flushExplicitDisplay();
        if (self->idle) {
            self->idle = false;
            QPointer<IdleNotifier> guard(self->owner);
            if (guard) {
                Q_EMIT guard->idleChanged();
            }
            if (guard) {
                Q_EMIT guard->resumed();
            }
        }
    }

    void attachExplicitDisplay(struct wl_display* display)
    {
        useExplicitDisplay = true;
        explicitDisplay = display;
        if (!explicitDisplay) {
            return;
        }
        explicitRegistry = wl_display_get_registry(explicitDisplay);
        if (!explicitRegistry) {
            qCWarning(lcIdleNotifier) << "Could not obtain the Wayland registry";
            explicitDisplay = nullptr;
            return;
        }
        static constexpr struct wl_registry_listener kRegistryListener = {
            .global = handleGlobal,
            .global_remove = handleGlobalRemove,
        };
        wl_registry_add_listener(explicitRegistry, &kRegistryListener, this);
        flushExplicitDisplay();
    }

    void teardownExplicitDisplay()
    {
        if (!useExplicitDisplay) {
            return;
        }
        if (explicitNotifier) {
            ext_idle_notifier_v1_destroy(explicitNotifier);
            explicitNotifier = nullptr;
            explicitNotifierName = 0;
            explicitNotifierVersion = 0;
        }
        if (explicitSeat) {
            destroySeat(explicitSeat, explicitSeatVersion);
            explicitSeat = nullptr;
            explicitSeatName = 0;
            explicitSeatVersion = 0;
        }
        if (explicitRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(explicitRegistry), nullptr);
            wl_registry_destroy(explicitRegistry);
            explicitRegistry = nullptr;
        }
        flushExplicitDisplay();
        explicitDisplay = nullptr;
    }

    void flushExplicitDisplay()
    {
        if (explicitDisplay) {
            wl_display_flush(explicitDisplay);
        }
    }

    static void handleIdled(void* data, struct ext_idle_notification_v1* notification)
    {
        auto* self = static_cast<Private*>(data);
        if (!self || self->notification != notification || self->idle)
            return;
        self->idle = true;
        QPointer<IdleNotifier> guard(self->owner);
        if (guard) {
            Q_EMIT guard->idleChanged();
        }
        if (guard) {
            Q_EMIT guard->idled();
        }
    }

    static void handleResumed(void* data, struct ext_idle_notification_v1* notification)
    {
        auto* self = static_cast<Private*>(data);
        if (!self || self->notification != notification || !self->idle)
            return;
        self->idle = false;
        QPointer<IdleNotifier> guard(self->owner);
        if (guard) {
            Q_EMIT guard->idleChanged();
        }
        if (guard) {
            Q_EMIT guard->resumed();
        }
    }

    uint32_t currentBoundVersion() const
    {
        if (useExplicitDisplay) {
            return explicitNotifier ? explicitNotifierVersion : 0;
        }
        auto* integration = LayerShellIntegration::instance();
        return integration ? integration->idleNotifierVersion() : 0;
    }

    void createNotification()
    {
        const QPointer<IdleNotifier> guard(owner);
        const uint64_t gen = ++armGeneration;
        destroyNotification();
        if (!guard || armGeneration != gen) {
            return;
        }
        if (timeout.count() <= 0)
            return;

        struct ext_idle_notifier_v1* notifier = nullptr;
        struct wl_seat* seat = nullptr;
        uint32_t version = 0;

        if (useExplicitDisplay) {
            if (!explicitDisplay) {
                qCWarning(lcIdleNotifier) << "Idle notification not armed: no Wayland display";
                return;
            }
            notifier = explicitNotifier;
            if (!notifier) {
                qCWarning(lcIdleNotifier) << "Idle notification not armed: compositor advertises no ext-idle-notifier";
                return;
            }
            seat = explicitSeat;
            if (!seat) {
                qCWarning(lcIdleNotifier) << "No input seat available for idle notification";
                return;
            }
            version = explicitNotifierVersion;
        } else {
            auto* integration = LayerShellIntegration::instance();
            if (!integration) {
                qCWarning(lcIdleNotifier) << "Idle notification not armed: no Wayland integration";
                return;
            }
            notifier = integration->idleNotifier();
            if (!notifier) {
                qCWarning(lcIdleNotifier) << "Idle notification not armed: compositor advertises no ext-idle-notifier";
                return;
            }
            auto* display = integration->display();
            if (!display) {
                qCWarning(lcIdleNotifier) << "Idle notification not armed: no Wayland display";
                return;
            }
            auto seats = display->inputDevices();
            if (seats.isEmpty()) {
                qCWarning(lcIdleNotifier) << "No input seat available for idle notification";
                return;
            }
            seat = seats.first()->wl_seat();
            if (!seat) {
                qCWarning(lcIdleNotifier) << "Idle notification not armed: the seat has no wl_seat";
                return;
            }
            version = integration->idleNotifierVersion();
        }

        const uint32_t proxyVersion = wl_proxy_get_version(reinterpret_cast<struct wl_proxy*>(notifier));
        const uint32_t effectiveVersion = std::min(version, proxyVersion);
        const bool useInputOnly =
            inputOnly && effectiveVersion >= EXT_IDLE_NOTIFIER_V1_GET_INPUT_IDLE_NOTIFICATION_SINCE_VERSION;
        if (inputOnly && !useInputOnly) {
            qCDebug(lcIdleNotifier).nospace()
                << "ext_idle_notifier_v1 bound at v" << effectiveVersion << ". Falling back to get_idle_notification";
        }

        static const struct ext_idle_notification_v1_listener listener = {
            .idled = handleIdled,
            .resumed = handleResumed,
        };
        auto ms =
            static_cast<uint32_t>(qMin(timeout.count(), static_cast<int64_t>(std::numeric_limits<uint32_t>::max())));
        notification = useInputOnly ? ext_idle_notifier_v1_get_input_idle_notification(notifier, ms, seat)
                                    : ext_idle_notifier_v1_get_idle_notification(notifier, ms, seat);
        if (notification) {
            ext_idle_notification_v1_add_listener(notification, &listener, this);
            flushExplicitDisplay();
        } else {
            // Every precondition passed and arming STILL produced nothing. This is exactly
            // the state isArmed() reports false for and the daemon burns its retry budget on,
            // so name it — the early-returns above are logged, and the one case where the
            // compositor simply hands back no object was the one left silent.
            qCWarning(lcIdleNotifier) << "Idle notification not armed: the compositor returned no notification object";
        }
    }

    void destroyNotification(bool notify = true)
    {
        if (notification) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(notification), nullptr);
            ext_idle_notification_v1_destroy(notification);
            notification = nullptr;
            flushExplicitDisplay();
        }
        // Clear the flag once, and announce the implicit resume the teardown causes. The
        // store used to be spelled twice (inside the guard and again unconditionally),
        // which read as if the guarded one could be skipped while the flag still had to
        // land — it cannot: this is the only writer here.
        if (idle) {
            idle = false;
            if (notify) {
                QPointer<IdleNotifier> guard(owner);
                if (guard) {
                    Q_EMIT guard->idleChanged();
                }
                if (guard) {
                    Q_EMIT guard->resumed();
                }
            }
        }
    }
};

IdleNotifier::IdleNotifier(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
}

IdleNotifier::IdleNotifier(struct wl_display* display, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->attachExplicitDisplay(display);
}

IdleNotifier::~IdleNotifier()
{
    d->destroyNotification(false);
    d->teardownExplicitDisplay();
}

void IdleNotifier::setTimeout(std::chrono::milliseconds timeout)
{
    if (timeout.count() < 0)
        timeout = std::chrono::milliseconds(0);
    if (d->timeout == timeout)
        return;
    d->timeout = timeout;
    const uint64_t gen = ++d->timeoutGeneration;
    QPointer<IdleNotifier> guard(this);
    d->createNotification();
    if (guard && d->timeoutGeneration == gen) {
        Q_EMIT timeoutChanged();
    }
}

std::chrono::milliseconds IdleNotifier::timeout() const
{
    return d->timeout;
}

void IdleNotifier::setInputOnly(bool inputOnly)
{
    if (d->inputOnly == inputOnly)
        return;
    d->inputOnly = inputOnly;
    const uint64_t gen = ++d->inputOnlyGeneration;
    QPointer<IdleNotifier> guard(this);
    if (d->timeout.count() > 0) {
        d->createNotification();
    }
    if (guard && d->inputOnlyGeneration == gen) {
        Q_EMIT inputOnlyChanged();
    }
}

bool IdleNotifier::isInputOnly() const
{
    return d->inputOnly;
}

bool IdleNotifier::isArmed() const
{
    return d->notification != nullptr;
}

bool IdleNotifier::isIdle() const
{
    return d->idle;
}

uint32_t IdleNotifier::boundVersion() const
{
    return d->currentBoundVersion();
}

bool IdleNotifier::isInputOnlySupported() const
{
    return boundVersion() >= EXT_IDLE_NOTIFIER_V1_GET_INPUT_IDLE_NOTIFICATION_SINCE_VERSION;
}

bool IdleNotifier::isSupported()
{
    auto* integration = LayerShellIntegration::instance();
    return integration && integration->idleNotifier();
}

uint32_t IdleNotifier::protocolVersion()
{
    auto* integration = LayerShellIntegration::instance();
    return integration ? integration->idleNotifierVersion() : 0;
}

} // namespace PhosphorWayland
