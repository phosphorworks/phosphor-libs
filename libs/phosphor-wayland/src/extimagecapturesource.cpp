// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/ExtImageCaptureSource.h>

#include <PhosphorWayland/ExtForeignToplevelList.h>

#include "qpa/ext_image_capture_source_protocol.h"
#include "qtwaylanddisplay_internal.h"
#include "waylandconnectionstate_internal.h"

#include <QLoggingCategory>
#include <QPointer>
#include <QScreen>
#include <QThread>
// Private Qt Wayland: no public API gives the wl_output of a QScreen.
#include <QtWaylandClient/private/qwaylandscreen_p.h>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

Q_LOGGING_CATEGORY(lcExtImageCaptureSource, "phosphorwayland.extimagecapturesource")

namespace PhosphorWayland {

namespace {

constexpr uint32_t kMaxOutputSourceManagerVersion = 1;
constexpr uint32_t kMaxToplevelSourceManagerVersion = 1;

struct AdvertisedGlobal
{
    uint32_t name = 0;
    uint32_t version = 0;
};

} // namespace

// =====================================================================
// ExtImageCaptureSource
// =====================================================================

struct ExtImageCaptureSource::Private
{
    struct ext_image_capture_source_v1* source = nullptr;
    std::shared_ptr<WaylandConnectionState> connection;

    ~Private()
    {
        if (source) {
            if (!connection || !connection->closed) {
                ext_image_capture_source_v1_destroy(source);
                if (connection) {
                    connection->flush();
                }
            }
            source = nullptr;
        }
    }
};

ExtImageCaptureSource createExtImageCaptureSource(struct ext_image_capture_source_v1* source,
                                                  std::shared_ptr<WaylandConnectionState> connection)
{
    if (!source) {
        return {};
    }
    return ExtImageCaptureSource(source, std::move(connection));
}

std::shared_ptr<WaylandConnectionState> extImageCaptureSourceConnection(const ExtImageCaptureSource& source)
{
    return source.d ? source.d->connection : nullptr;
}

ExtImageCaptureSource::ExtImageCaptureSource() = default;

ExtImageCaptureSource::ExtImageCaptureSource(struct ext_image_capture_source_v1* source,
                                             std::shared_ptr<WaylandConnectionState> connection)
    : d(std::make_unique<Private>())
{
    d->source = source;
    d->connection = std::move(connection);
}

ExtImageCaptureSource::~ExtImageCaptureSource() = default;

ExtImageCaptureSource::ExtImageCaptureSource(ExtImageCaptureSource&& other) noexcept = default;

ExtImageCaptureSource& ExtImageCaptureSource::operator=(ExtImageCaptureSource&& other) noexcept = default;

bool ExtImageCaptureSource::isValid() const noexcept
{
    return d && d->source != nullptr && (!d->connection || !d->connection->closed);
}

struct ext_image_capture_source_v1* ExtImageCaptureSource::rawHandle() const noexcept
{
    return isValid() ? d->source : nullptr;
}

void ExtImageCaptureSource::reset()
{
    d.reset();
}

// =====================================================================
// ExtImageCaptureSourceManager::Private
// =====================================================================

class ExtImageCaptureSourceManager::Private
{
public:
    ExtImageCaptureSourceManager* owner = nullptr;
    QPointer<QtWaylandClient::QWaylandDisplay> qtDisplay;
    bool fromQtConstructor = false;
    std::shared_ptr<WaylandConnectionState> connection;
    struct wl_registry* registry = nullptr;
    bool ownsRegistry = false;

    std::vector<AdvertisedGlobal> advertisedOutput;
    struct ext_output_image_capture_source_manager_v1* outputManager = nullptr;
    uint32_t outputManagerName = 0;

    std::vector<AdvertisedGlobal> advertisedToplevel;
    struct ext_foreign_toplevel_image_capture_source_manager_v1* toplevelManager = nullptr;
    uint32_t toplevelManagerName = 0;

    bool reportedOutput = false;
    bool reportedToplevel = false;
    bool suppressSignals = false;

    void reportAvailability()
    {
        const bool nowOutput = (outputManager != nullptr);
        const bool nowToplevel = (toplevelManager != nullptr);
        const bool outputChanged = (nowOutput != reportedOutput);
        const bool toplevelChanged = (nowToplevel != reportedToplevel);
        reportedOutput = nowOutput;
        reportedToplevel = nowToplevel;
        if (suppressSignals || (!outputChanged && !toplevelChanged)) {
            return;
        }
        QPointer<ExtImageCaptureSourceManager> guard(owner);
        if (outputChanged && guard) {
            Q_EMIT guard->outputSourceSupportedChanged(nowOutput);
        }
        if (toplevelChanged && guard) {
            Q_EMIT guard->toplevelSourceSupportedChanged(nowToplevel);
        }
        if (guard) {
            Q_EMIT guard->availabilityChanged();
        }
    }

    void bindAdvertisedOutput()
    {
        if (outputManager || !registry || advertisedOutput.empty() || (connection && connection->closed)) {
            return;
        }
        const AdvertisedGlobal global = advertisedOutput.front();
        const uint32_t bindVersion = std::min(global.version, kMaxOutputSourceManagerVersion);
        outputManager = static_cast<struct ext_output_image_capture_source_manager_v1*>(wl_registry_bind(
            registry, global.name, &ext_output_image_capture_source_manager_v1_interface, bindVersion));
        if (!outputManager) {
            qCWarning(lcExtImageCaptureSource) << "Failed to bind ext_output_image_capture_source_manager_v1";
            return;
        }
        outputManagerName = global.name;
        qCDebug(lcExtImageCaptureSource).nospace()
            << "Bound ext_output_image_capture_source_manager_v1 v" << bindVersion;
    }

    void bindAdvertisedToplevel()
    {
        if (toplevelManager || !registry || advertisedToplevel.empty() || (connection && connection->closed)) {
            return;
        }
        const AdvertisedGlobal global = advertisedToplevel.front();
        const uint32_t bindVersion = std::min(global.version, kMaxToplevelSourceManagerVersion);
        toplevelManager = static_cast<struct ext_foreign_toplevel_image_capture_source_manager_v1*>(wl_registry_bind(
            registry, global.name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, bindVersion));
        if (!toplevelManager) {
            qCWarning(lcExtImageCaptureSource) << "Failed to bind ext_foreign_toplevel_image_capture_source_manager_v1";
            return;
        }
        toplevelManagerName = global.name;
        qCDebug(lcExtImageCaptureSource).nospace()
            << "Bound ext_foreign_toplevel_image_capture_source_manager_v1 v" << bindVersion;
    }

    void bindGlobal(struct wl_registry* reg, uint32_t name, const char* interface, uint32_t version)
    {
        if (!reg || !interface || version == 0) {
            return;
        }
        if (std::strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0) {
            const auto existing =
                std::find_if(advertisedOutput.begin(), advertisedOutput.end(), [name](const AdvertisedGlobal& g) {
                    return g.name == name;
                });
            if (existing == advertisedOutput.end()) {
                advertisedOutput.push_back(AdvertisedGlobal{name, version});
            }
            if (!ownsRegistry) {
                registry = reg;
            }
            if (outputManager) {
                return;
            }
            bindAdvertisedOutput();
            if (outputManager && connection) {
                connection->flush();
            }
            reportAvailability();
            return;
        }

        if (std::strcmp(interface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) == 0) {
            const auto existing =
                std::find_if(advertisedToplevel.begin(), advertisedToplevel.end(), [name](const AdvertisedGlobal& g) {
                    return g.name == name;
                });
            if (existing == advertisedToplevel.end()) {
                advertisedToplevel.push_back(AdvertisedGlobal{name, version});
            }
            if (!ownsRegistry) {
                registry = reg;
            }
            if (toplevelManager) {
                return;
            }
            bindAdvertisedToplevel();
            if (toplevelManager && connection) {
                connection->flush();
            }
            reportAvailability();
        }
    }

    void handleGlobalRemoval(uint32_t name)
    {
        std::erase_if(advertisedOutput, [name](const AdvertisedGlobal& g) {
            return g.name == name;
        });
        std::erase_if(advertisedToplevel, [name](const AdvertisedGlobal& g) {
            return g.name == name;
        });

        const bool sendDestroy = !connection || !connection->closed;
        bool changed = false;
        if (outputManager && name == outputManagerName) {
            qCDebug(lcExtImageCaptureSource) << "ext_output_image_capture_source_manager_v1 global removed";
            if (sendDestroy) {
                ext_output_image_capture_source_manager_v1_destroy(outputManager);
            }
            outputManager = nullptr;
            outputManagerName = 0;
            bindAdvertisedOutput();
            changed = true;
        }
        if (toplevelManager && name == toplevelManagerName) {
            qCDebug(lcExtImageCaptureSource) << "ext_foreign_toplevel_image_capture_source_manager_v1 global removed";
            if (sendDestroy) {
                ext_foreign_toplevel_image_capture_source_manager_v1_destroy(toplevelManager);
            }
            toplevelManager = nullptr;
            toplevelManagerName = 0;
            bindAdvertisedToplevel();
            changed = true;
        }
        if (changed) {
            if (sendDestroy && connection) {
                connection->flush();
            }
            reportAvailability();
        }
    }

    void abandonConnection(bool notify)
    {
        auto oldConn = connection;
        QPointer<ExtImageCaptureSourceManager> guard(owner);

        // Clear all proxies and manager state before notifying child callbacks.
        outputManager = nullptr;
        outputManagerName = 0;
        toplevelManager = nullptr;
        toplevelManagerName = 0;
        advertisedOutput.clear();
        advertisedToplevel.clear();
        if (registry && ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
        }
        registry = nullptr;
        ownsRegistry = false;

        if (oldConn) {
            oldConn->markClosed();
        }
        if (notify && guard) {
            guard->d->reportAvailability();
        }
    }

    void teardown()
    {
        const bool sendDestroy = connection && !connection->closed;
        if (outputManager) {
            if (sendDestroy) {
                ext_output_image_capture_source_manager_v1_destroy(outputManager);
            }
            outputManager = nullptr;
            outputManagerName = 0;
        }
        if (toplevelManager) {
            if (sendDestroy) {
                ext_foreign_toplevel_image_capture_source_manager_v1_destroy(toplevelManager);
            }
            toplevelManager = nullptr;
            toplevelManagerName = 0;
        }
        advertisedOutput.clear();
        advertisedToplevel.clear();
        if (registry && ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
            if (sendDestroy) {
                wl_registry_destroy(registry);
            }
        }
        registry = nullptr;
        ownsRegistry = false;
        if (sendDestroy && connection) {
            connection->flush();
        }
        // Do NOT mark connection->closed here: existing ExtImageCaptureSource
        // objects remain valid after the manager is destroyed per protocol spec.
    }

    static void handleGlobal(void* data, struct wl_registry* reg, uint32_t name, const char* interface,
                             uint32_t version)
    {
        if (!data) {
            return;
        }
        static_cast<Private*>(data)->bindGlobal(reg, name, interface, version);
    }

    static void handleGlobalRemove(void* data, struct wl_registry*, uint32_t name)
    {
        if (!data) {
            return;
        }
        static_cast<Private*>(data)->handleGlobalRemoval(name);
    }

    static constexpr struct wl_registry_listener s_registryListener = {
        .global = &handleGlobal,
        .global_remove = &handleGlobalRemove,
    };
};

// =====================================================================
// ExtImageCaptureSourceManager
// =====================================================================

ExtImageCaptureSourceManager::ExtImageCaptureSourceManager(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->fromQtConstructor = true;

    QtWaylandClient::QWaylandDisplay* qtDisplay = qtWaylandDisplay();
    if (qtDisplay) {
        const bool onGuiThread = QThread::currentThread() == qtDisplay->thread();
        Q_ASSERT_X(onGuiThread, "ExtImageCaptureSourceManager", "construct on the GUI thread");
        if (!onGuiThread) {
            qCWarning(lcExtImageCaptureSource)
                << "ExtImageCaptureSourceManager constructed off the GUI thread stays inert";
            qtDisplay = nullptr;
        }
    }
    if (!qtDisplay) {
        qCDebug(lcExtImageCaptureSource) << "No Wayland display. ExtImageCaptureSourceManager stays inert";
        return;
    }

    d->qtDisplay = qtDisplay;
    d->connection = std::make_shared<WaylandConnectionState>();
    d->connection->display = qtDisplay->wl_display();

    const auto onGlobalAdded = [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
        if (!d->qtDisplay) {
            return;
        }
        struct wl_display* currentDisplay = d->qtDisplay->wl_display();
        if (!currentDisplay) {
            return;
        }
        if (d->connection && (d->connection->closed || d->connection->display != currentDisplay)) {
            QPointer<ExtImageCaptureSourceManager> self(this);
            d->abandonConnection(true);
            if (!self || !d->qtDisplay) {
                return;
            }
            d->connection = std::make_shared<WaylandConnectionState>();
            d->connection->display = currentDisplay;
            trackQtDisplayClose(d->qtDisplay.data(), d->connection);
        }
        d->bindGlobal(global.registry, global.id, global.interface.toLatin1().constData(), global.version);
    };

    d->suppressSignals = true;
    const auto globals = qtDisplay->globals();
    for (const auto& global : globals) {
        onGlobalAdded(global);
    }
    d->suppressSignals = false;

    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalAdded, this, onGlobalAdded);
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalRemoved, this,
            [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
                if (d->connection
                    && (d->connection->closed
                        || (d->connection->display && wl_display_get_error(d->connection->display) != 0))) {
                    d->abandonConnection(true);
                    return;
                }
                d->handleGlobalRemoval(global.id);
            });
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::connected, this, [this] {
        if (d->qtDisplay && d->connection
            && (d->connection->closed || d->connection->display != d->qtDisplay->wl_display())) {
            d->abandonConnection(true);
        }
    });
    connect(qtDisplay, &QObject::destroyed, this, [this] {
        d->qtDisplay = nullptr;
        d->abandonConnection(true);
    });
    trackQtDisplayClose(qtDisplay, d->connection);
}

ExtImageCaptureSourceManager::ExtImageCaptureSourceManager(struct wl_display* display, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->fromQtConstructor = false;
    if (!display) {
        qCDebug(lcExtImageCaptureSource) << "No Wayland display. ExtImageCaptureSourceManager stays inert";
        return;
    }

    d->connection = std::make_shared<WaylandConnectionState>();
    d->connection->display = display;
    d->registry = wl_display_get_registry(display);
    if (!d->registry) {
        qCWarning(lcExtImageCaptureSource) << "Failed to acquire wl_registry for ExtImageCaptureSourceManager";
        d->connection->display = nullptr;
        return;
    }
    d->ownsRegistry = true;
    wl_registry_add_listener(d->registry, &Private::s_registryListener, d.get());
    d->connection->flush();
}

ExtImageCaptureSourceManager::~ExtImageCaptureSourceManager()
{
    d->teardown();
}

bool ExtImageCaptureSourceManager::isOutputSourceSupported() const
{
    return d->outputManager != nullptr;
}

bool ExtImageCaptureSourceManager::isToplevelSourceSupported() const
{
    return d->toplevelManager != nullptr;
}

ExtImageCaptureSource ExtImageCaptureSourceManager::createOutputSource(struct wl_output* output) const
{
    if (!d->outputManager || !output || (d->connection && d->connection->closed)) {
        return {};
    }
    struct ext_image_capture_source_v1* raw =
        ext_output_image_capture_source_manager_v1_create_source(d->outputManager, output);
    if (!raw) {
        qCWarning(lcExtImageCaptureSource) << "Failed to create output image capture source";
        return {};
    }
    if (d->connection) {
        d->connection->flush();
    }
    return createExtImageCaptureSource(raw, d->connection);
}

ExtImageCaptureSource ExtImageCaptureSourceManager::createOutputSource(QScreen* screen) const
{
    if (!d->fromQtConstructor) {
        qCWarning(lcExtImageCaptureSource) << "createOutputSource(QScreen*) requires an instance on Qt's display";
        return {};
    }
    if (!screen || !screen->handle()) {
        return {};
    }
    auto* wlScreen = dynamic_cast<QtWaylandClient::QWaylandScreen*>(screen->handle());
    if (!wlScreen || !wlScreen->output()) {
        return {};
    }
    return createOutputSource(wlScreen->output());
}

ExtImageCaptureSource
ExtImageCaptureSourceManager::createToplevelSource(struct ext_foreign_toplevel_handle_v1* handle) const
{
    if (!d->toplevelManager || !handle || (d->connection && d->connection->closed)) {
        return {};
    }
    struct ext_image_capture_source_v1* raw =
        ext_foreign_toplevel_image_capture_source_manager_v1_create_source(d->toplevelManager, handle);
    if (!raw) {
        qCWarning(lcExtImageCaptureSource) << "Failed to create toplevel image capture source";
        return {};
    }
    if (d->connection) {
        d->connection->flush();
    }
    return createExtImageCaptureSource(raw, d->connection);
}

ExtImageCaptureSource ExtImageCaptureSourceManager::createToplevelSource(const ExtForeignToplevelHandle* handle) const
{
    if (!handle || handle->isClosed()) {
        return {};
    }
    if (auto handleConn = extForeignToplevelHandleConnection(*handle);
        handleConn && d->connection && (handleConn->closed || handleConn->display != d->connection->display)) {
        qCWarning(lcExtImageCaptureSource)
            << "createToplevelSource() refused: toplevel handle belongs to a closed or different Wayland display";
        return {};
    }
    return createToplevelSource(handle->rawHandle());
}

} // namespace PhosphorWayland
