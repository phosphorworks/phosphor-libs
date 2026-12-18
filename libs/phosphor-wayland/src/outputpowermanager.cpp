// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/OutputPowerManager.h>

#include "qpa/output_power_protocol.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QPointer>
#include <QScreen>
#include <QtGui/qguiapplication_platform.h>
// Private Qt Wayland: fallback wl_output global id lookup on wl_output < v4.
#include <QtWaylandClient/private/qwaylandscreen_p.h>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

Q_LOGGING_CATEGORY(lcOutputPower, "phosphorwayland.outputpower")

namespace PhosphorWayland {

namespace {

constexpr uint32_t kMaxOutputVersion = 4;
constexpr uint32_t kMaxPowerManagerVersion = 1;

struct wl_display* resolveQtWaylandDisplay()
{
    auto* gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (!gui) {
        return nullptr;
    }
    if (auto* wayland = gui->nativeInterface<QNativeInterface::QWaylandApplication>()) {
        return wayland->display();
    }
    return nullptr;
}

QString screenNameForRegistryId(uint32_t registryName)
{
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        return {};
    }
    const auto screens = QGuiApplication::screens();
    for (QScreen* screen : screens) {
        if (!screen || !screen->handle()) {
            continue;
        }
        auto* wlScreen = dynamic_cast<QtWaylandClient::QWaylandScreen*>(screen->handle());
        if (wlScreen && wlScreen->outputId() == registryName) {
            return screen->name();
        }
    }
    return {};
}

} // namespace

class OutputPowerManager::Private
{
public:
    struct Output
    {
        Private* parent = nullptr;
        uint32_t registryName = 0;
        uint32_t boundVersion = 0;
        struct wl_output* wlOutput = nullptr;
        struct zwlr_output_power_v1* power = nullptr;
        QString screenName;
        OutputPowerManager::Mode mode = OutputPowerManager::Mode::On;
        bool hasMode = false;
        bool failed = false;
        bool pendingFailedSignal = false;
        bool hasFallbackName = false;
    };

    OutputPowerManager* owner = nullptr;
    struct wl_display* display = nullptr;
    struct wl_registry* registry = nullptr;
    struct zwlr_output_power_manager_v1* manager = nullptr;
    uint32_t managerName = 0;
    bool isQtDisplay = false;
    std::vector<std::unique_ptr<Output>> outputs;

    void flush() const
    {
        if (display) {
            wl_display_flush(display);
        }
    }

    static void destroyPowerProxy(Output& output)
    {
        if (!output.power) {
            return;
        }
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(output.power), nullptr);
        zwlr_output_power_v1_destroy(output.power);
        output.power = nullptr;
    }

    static void destroyWlOutputProxy(Output& output)
    {
        if (!output.wlOutput) {
            return;
        }
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(output.wlOutput), nullptr);
        if (output.boundVersion >= 3) {
            wl_output_release(output.wlOutput);
        } else {
            wl_output_destroy(output.wlOutput);
        }
        output.wlOutput = nullptr;
    }

    bool acquirePower(Output& output)
    {
        if (!manager || !output.wlOutput || output.power || output.failed) {
            return false;
        }
        output.hasMode = false;
        output.pendingFailedSignal = false;
        output.power = zwlr_output_power_manager_v1_get_output_power(manager, output.wlOutput);
        if (!output.power) {
            qCWarning(lcOutputPower) << "Failed to create zwlr_output_power_v1 for output" << output.registryName;
            return false;
        }
        zwlr_output_power_v1_add_listener(output.power, &s_powerListener, &output);
        return true;
    }

    void assignOutputName(Output& output, const QString& newName, bool fallback)
    {
        if (newName.isEmpty()) {
            return;
        }
        if (output.screenName == newName && output.hasFallbackName == fallback) {
            return;
        }
        const bool changed = (output.screenName != newName);
        output.screenName = newName;
        output.hasFallbackName = fallback;

        if (output.failed) {
            if (output.pendingFailedSignal) {
                output.pendingFailedSignal = false;
                const QString nameCopy = output.screenName;
                QPointer<OutputPowerManager> guard(owner);
                if (guard) {
                    Q_EMIT guard->outputFailed(nameCopy);
                }
            }
            return;
        }
        if (!changed || !output.power) {
            return;
        }
        const QString nameCopy = output.screenName;
        const bool shouldEmitMode = output.hasMode;
        const bool modeOn = (output.mode == OutputPowerManager::Mode::On);

        QPointer<OutputPowerManager> guard(owner);
        if (guard) {
            Q_EMIT guard->outputsChanged();
        }
        if (shouldEmitMode && guard) {
            Q_EMIT guard->outputPowerChanged(nameCopy, modeOn);
        }
    }

    void resolveFallbackName(Output& output)
    {
        if (output.boundVersion >= 4 || (!output.screenName.isEmpty() && !output.hasFallbackName)) {
            return;
        }
        if (isQtDisplay) {
            const QString qtName = screenNameForRegistryId(output.registryName);
            if (!qtName.isEmpty()) {
                assignOutputName(output, qtName, false);
                return;
            }
        }
        if (output.screenName.isEmpty()) {
            assignOutputName(output, QStringLiteral("output-%1").arg(output.registryName), true);
        }
    }

    void resolveFallbackNamesForScreen(QScreen* screen)
    {
        if (!isQtDisplay || !screen || !screen->handle() || screen->name().isEmpty()) {
            return;
        }
        auto* wlScreen = dynamic_cast<QtWaylandClient::QWaylandScreen*>(screen->handle());
        if (!wlScreen) {
            return;
        }
        const uint32_t outputId = wlScreen->outputId();
        for (const auto& output : outputs) {
            if (output->registryName == outputId && output->boundVersion < 4
                && (output->screenName.isEmpty() || output->hasFallbackName)) {
                assignOutputName(*output, screen->name(), false);
                return;
            }
        }
    }

    void releaseManager(bool notify)
    {
        if (!manager) {
            return;
        }
        bool hadNamedPower = false;
        for (const auto& output : outputs) {
            if (output->power && !output->failed && !output->screenName.isEmpty()) {
                hadNamedPower = true;
            }
            destroyPowerProxy(*output);
            output->hasMode = false;
            output->failed = false;
            output->pendingFailedSignal = false;
        }
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(manager), nullptr);
        zwlr_output_power_manager_v1_destroy(manager);
        manager = nullptr;
        managerName = 0;
        flush();

        if (!notify) {
            return;
        }
        QPointer<OutputPowerManager> guard(owner);
        if (hadNamedPower && guard) {
            Q_EMIT guard->outputsChanged();
        }
        if (guard) {
            Q_EMIT guard->availableChanged(false);
        }
    }

    void teardown(bool notify)
    {
        if (!display && !registry && !manager && outputs.empty()) {
            return;
        }
        const bool wasAvailable = (manager != nullptr);
        bool hadNamedPower = false;
        for (const auto& output : outputs) {
            if (output->power && !output->failed && !output->screenName.isEmpty()) {
                hadNamedPower = true;
            }
            destroyPowerProxy(*output);
            destroyWlOutputProxy(*output);
        }
        outputs.clear();

        if (manager) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(manager), nullptr);
            zwlr_output_power_manager_v1_destroy(manager);
            manager = nullptr;
            managerName = 0;
        }
        if (registry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
            wl_registry_destroy(registry);
            registry = nullptr;
        }
        flush();
        display = nullptr;

        if (!notify) {
            return;
        }
        QPointer<OutputPowerManager> guard(owner);
        if (hadNamedPower && guard) {
            Q_EMIT guard->outputsChanged();
        }
        if (wasAvailable && guard) {
            Q_EMIT guard->availableChanged(false);
        }
    }

    void init(struct wl_display* wlDisplay)
    {
        display = wlDisplay;
        if (!display) {
            qCDebug(lcOutputPower) << "No Wayland display. OutputPowerManager remains unavailable";
            return;
        }
        registry = wl_display_get_registry(display);
        if (!registry) {
            qCWarning(lcOutputPower) << "Failed to acquire wl_registry for OutputPowerManager";
            display = nullptr;
            return;
        }
        wl_registry_add_listener(registry, &s_registryListener, this);
        flush();
    }

    // ── wl_registry listeners ───────────────────────────────────────────────

    static void handleGlobal(void* data, struct wl_registry* reg, uint32_t name, const char* interface,
                             uint32_t version)
    {
        if (!data || !interface) {
            return;
        }
        auto* self = static_cast<Private*>(data);

        if (std::strcmp(interface, zwlr_output_power_manager_v1_interface.name) == 0) {
            if (self->manager) {
                return;
            }
            if (version == 0) {
                qCWarning(lcOutputPower) << "Ignoring zwlr_output_power_manager_v1 global with version 0";
                return;
            }
            const uint32_t bindVersion = std::min(version, kMaxPowerManagerVersion);
            self->manager = static_cast<struct zwlr_output_power_manager_v1*>(
                wl_registry_bind(reg, name, &zwlr_output_power_manager_v1_interface, bindVersion));
            if (!self->manager) {
                qCWarning(lcOutputPower) << "Failed to bind zwlr_output_power_manager_v1";
                return;
            }
            self->managerName = name;
            qCDebug(lcOutputPower).nospace() << "Bound zwlr_output_power_manager_v1 v" << bindVersion;

            bool anyNamedAcquired = false;
            for (const auto& output : self->outputs) {
                if (self->acquirePower(*output) && !output->screenName.isEmpty()) {
                    anyNamedAcquired = true;
                }
            }
            self->flush();

            QPointer<OutputPowerManager> guard(self->owner);
            if (anyNamedAcquired && guard) {
                Q_EMIT guard->outputsChanged();
            }
            if (guard) {
                Q_EMIT guard->availableChanged(true);
            }
            return;
        }

        if (std::strcmp(interface, wl_output_interface.name) == 0) {
            for (const auto& existing : self->outputs) {
                if (existing->registryName == name) {
                    return;
                }
            }
            if (version == 0) {
                qCWarning(lcOutputPower) << "Ignoring wl_output global" << name << "with version 0";
                return;
            }
            const uint32_t bindVersion = std::min(version, kMaxOutputVersion);
            auto* wlOutput =
                static_cast<struct wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, bindVersion));
            if (!wlOutput) {
                qCWarning(lcOutputPower) << "Failed to bind wl_output" << name;
                return;
            }
            auto output = std::make_unique<Output>();
            output->parent = self;
            output->registryName = name;
            output->boundVersion = bindVersion;
            output->wlOutput = wlOutput;
            wl_output_add_listener(wlOutput, &s_outputListener, output.get());

            Output& added = *output;
            self->outputs.push_back(std::move(output));

            if (self->manager) {
                self->acquirePower(added);
            }
            self->flush();

            // wl_output v1 sends no `done` or `name` event, so resolve a fallback name now.
            if (bindVersion < 2) {
                self->resolveFallbackName(added);
            }
        }
    }

    static void handleGlobalRemove(void* data, struct wl_registry*, uint32_t name)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);

        if (self->manager && name == self->managerName) {
            qCDebug(lcOutputPower) << "zwlr_output_power_manager_v1 global removed";
            self->releaseManager(true);
            return;
        }

        for (auto it = self->outputs.begin(); it != self->outputs.end(); ++it) {
            if ((*it)->registryName != name) {
                continue;
            }
            const bool hadNamedPower = ((*it)->power != nullptr && !(*it)->failed && !(*it)->screenName.isEmpty());
            destroyPowerProxy(**it);
            destroyWlOutputProxy(**it);
            self->outputs.erase(it);
            self->flush();

            if (hadNamedPower) {
                QPointer<OutputPowerManager> guard(self->owner);
                if (guard) {
                    Q_EMIT guard->outputsChanged();
                }
            }
            return;
        }
    }

    // ── wl_output listeners ─────────────────────────────────────────────────

    static void handleOutputGeometry(void*, struct wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*,
                                     const char*, int32_t)
    {
    }

    static void handleOutputMode(void*, struct wl_output*, uint32_t, int32_t, int32_t, int32_t)
    {
    }

    static void handleOutputDone(void* data, struct wl_output* wlOutput)
    {
        if (!data) {
            return;
        }
        auto* output = static_cast<Output*>(data);
        if (!output->parent || output->wlOutput != wlOutput) {
            return;
        }
        if (output->boundVersion < 4) {
            output->parent->resolveFallbackName(*output);
        }
    }

    static void handleOutputScale(void*, struct wl_output*, int32_t)
    {
    }

    static void handleOutputName(void* data, struct wl_output* wlOutput, const char* name)
    {
        if (!data || !name) {
            return;
        }
        auto* output = static_cast<Output*>(data);
        if (!output->parent || output->wlOutput != wlOutput) {
            return;
        }
        output->parent->assignOutputName(*output, QString::fromUtf8(name), false);
    }

    static void handleOutputDescription(void*, struct wl_output*, const char*)
    {
    }

    // ── zwlr_output_power_v1 listeners ──────────────────────────────────────

    static void handlePowerMode(void* data, struct zwlr_output_power_v1* power, uint32_t rawMode)
    {
        if (!data) {
            return;
        }
        auto* output = static_cast<Output*>(data);
        if (!output->parent || output->power != power || output->failed) {
            return;
        }
        if (rawMode != ZWLR_OUTPUT_POWER_V1_MODE_OFF && rawMode != ZWLR_OUTPUT_POWER_V1_MODE_ON) {
            qCWarning(lcOutputPower) << "Ignoring invalid zwlr_output_power_v1 mode" << rawMode;
            return;
        }
        const auto nextMode =
            (rawMode == ZWLR_OUTPUT_POWER_V1_MODE_ON) ? OutputPowerManager::Mode::On : OutputPowerManager::Mode::Off;
        const bool changed = !output->hasMode || output->mode != nextMode;
        output->hasMode = true;
        output->mode = nextMode;

        if (!changed || output->screenName.isEmpty()) {
            return;
        }
        const QString nameCopy = output->screenName;
        QPointer<OutputPowerManager> guard(output->parent->owner);
        if (guard) {
            Q_EMIT guard->outputPowerChanged(nameCopy, nextMode == OutputPowerManager::Mode::On);
        }
    }

    static void handlePowerFailed(void* data, struct zwlr_output_power_v1* power)
    {
        if (!data) {
            return;
        }
        auto* output = static_cast<Output*>(data);
        if (!output->parent || output->power != power) {
            return;
        }
        Private* self = output->parent;
        const QString failedName = output->screenName;
        output->failed = true;
        output->hasMode = false;
        destroyPowerProxy(*output);
        self->flush();

        qCDebug(lcOutputPower) << "zwlr_output_power_v1 failed for output"
                               << (failedName.isEmpty() ? QString::number(output->registryName) : failedName);

        if (failedName.isEmpty()) {
            output->pendingFailedSignal = true;
            return;
        }
        QPointer<OutputPowerManager> guard(self->owner);
        if (guard) {
            Q_EMIT guard->outputsChanged();
        }
        if (guard) {
            Q_EMIT guard->outputFailed(failedName);
        }
    }

    static constexpr struct wl_registry_listener s_registryListener = {
        .global = handleGlobal,
        .global_remove = handleGlobalRemove,
    };

    static constexpr struct wl_output_listener s_outputListener = {
        .geometry = handleOutputGeometry,
        .mode = handleOutputMode,
        .done = handleOutputDone,
        .scale = handleOutputScale,
        .name = handleOutputName,
        .description = handleOutputDescription,
    };

    static constexpr struct zwlr_output_power_v1_listener s_powerListener = {
        .mode = handlePowerMode,
        .failed = handlePowerFailed,
    };
};

OutputPowerManager::OutputPowerManager(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->isQtDisplay = true;

    struct wl_display* wlDisplay = resolveQtWaylandDisplay();
    d->init(wlDisplay);

    if (auto* gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance()); gui && d->display) {
        connect(gui, &QGuiApplication::screenAdded, this, [this](QScreen* screen) {
            d->resolveFallbackNamesForScreen(screen);
        });
        // Qt deletes the platform integration (closing wl_display) after
        // QGuiApplication emits destroyed(). Tear down proxies while the
        // connection is still open.
        connect(gui, &QObject::destroyed, this, [this] {
            d->teardown(true);
        });
    }
}

OutputPowerManager::OutputPowerManager(struct wl_display* display, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->isQtDisplay = false;
    d->init(display);
}

OutputPowerManager::~OutputPowerManager()
{
    d->teardown(false);
}

bool OutputPowerManager::isAvailable() const
{
    return d->manager != nullptr;
}

QStringList OutputPowerManager::outputNames() const
{
    QStringList names;
    names.reserve(static_cast<qsizetype>(d->outputs.size()));
    for (const auto& output : d->outputs) {
        if (output->power && !output->failed && !output->screenName.isEmpty() && !names.contains(output->screenName)) {
            names.append(output->screenName);
        }
    }
    return names;
}

std::optional<OutputPowerManager::Mode> OutputPowerManager::mode(const QString& screenName) const
{
    if (screenName.isEmpty()) {
        return std::nullopt;
    }
    for (auto it = std::rbegin(d->outputs); it != std::rend(d->outputs); ++it) {
        const auto& output = *it;
        if (output->screenName == screenName && output->power && !output->failed && output->hasMode) {
            return output->mode;
        }
    }
    return std::nullopt;
}

bool OutputPowerManager::isOutputOn(const QString& screenName) const
{
    const auto current = mode(screenName);
    return current.has_value() && *current == Mode::On;
}

bool OutputPowerManager::setOutputPower(const QString& screenName, bool on)
{
    return setOutputMode(screenName, on ? Mode::On : Mode::Off);
}

bool OutputPowerManager::setOutputMode(const QString& screenName, Mode targetMode)
{
    if (!d->manager || screenName.isEmpty()) {
        return false;
    }
    const uint32_t rawMode = (targetMode == Mode::On) ? ZWLR_OUTPUT_POWER_V1_MODE_ON : ZWLR_OUTPUT_POWER_V1_MODE_OFF;
    bool sentAny = false;
    for (const auto& output : d->outputs) {
        if (output->screenName == screenName && output->power && !output->failed) {
            zwlr_output_power_v1_set_mode(output->power, rawMode);
            sentAny = true;
        }
    }
    if (sentAny) {
        d->flush();
    }
    return sentAny;
}

bool OutputPowerManager::setAllOutputsPower(bool on)
{
    if (!d->manager) {
        return false;
    }
    const uint32_t rawMode = on ? ZWLR_OUTPUT_POWER_V1_MODE_ON : ZWLR_OUTPUT_POWER_V1_MODE_OFF;
    bool sentAny = false;
    for (const auto& output : d->outputs) {
        if (output->power && !output->failed) {
            zwlr_output_power_v1_set_mode(output->power, rawMode);
            sentAny = true;
        }
    }
    if (sentAny) {
        d->flush();
    }
    return sentAny;
}

} // namespace PhosphorWayland
