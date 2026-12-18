// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <memory>
#include <optional>

struct wl_display;

namespace PhosphorWayland {

/**
 * @brief Client-side wrapper around `zwlr_output_power_manager_v1`.
 *
 * Binds `zwlr_output_power_manager_v1` (v1) and tracks every `wl_output` across
 * hotplug, holding one `zwlr_output_power_v1` handle per output. Exposes
 * protocol availability, per-output power mode (`Mode::On` / `Mode::Off`),
 * power control requests, and change / failure signals.
 *
 * Connects directly to Qt's active Wayland display through
 * `QNativeInterface::QWaylandApplication`, so it works on any Qt Wayland
 * session without requiring the `phosphorwayland` QPA shell integration. On
 * non-Wayland sessions, or when the compositor does not advertise
 * `zwlr_output_power_manager_v1`, the manager remains inert with `available`
 * set to false.
 *
 * Construct one instance per process that needs DPMS control. Some compositors
 * treat `zwlr_output_power_v1` as exclusive per output and fail competing
 * handles.
 *
 * Threading: call every method on the GUI thread (or the thread that
 * dispatches the supplied `wl_display`).
 */
class PHOSPHORWAYLAND_EXPORT OutputPowerManager : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(OutputPowerManager)
    Q_PROPERTY(bool available READ isAvailable NOTIFY availableChanged FINAL)
    Q_PROPERTY(QStringList outputNames READ outputNames NOTIFY outputsChanged FINAL)

public:
    enum class Mode : uint8_t {
        Off = 0,
        On = 1,
    };
    Q_ENUM(Mode)

    /// Connect to Qt's active Wayland display. Inert on non-Wayland sessions.
    explicit OutputPowerManager(QObject* parent = nullptr);

    /// Connect to an explicit Wayland display (null stays inert). Intended for
    /// tests and callers that own a `wl_display` directly.
    explicit OutputPowerManager(struct wl_display* display, QObject* parent);

    ~OutputPowerManager() override;

    /// True while `zwlr_output_power_manager_v1` is bound and live.
    [[nodiscard]] bool isAvailable() const;

    /// Names of outputs that currently hold a live `zwlr_output_power_v1` handle.
    [[nodiscard]] QStringList outputNames() const;

    /// Last reported power mode for @p screenName, or `std::nullopt` if the
    /// output is unknown, failed, or has not reported a mode yet.
    [[nodiscard]] std::optional<Mode> mode(const QString& screenName) const;

    /// Returns true when @p screenName has a live power handle whose last
    /// reported mode is `Mode::On`.
    [[nodiscard]] Q_INVOKABLE bool isOutputOn(const QString& screenName) const;

    /// Request power @p on (`Mode::On` when true, `Mode::Off` when false) for
    /// @p screenName. Returns true if the request was sent to a live handle.
    Q_INVOKABLE bool setOutputPower(const QString& screenName, bool on);

    /// Request @p mode for @p screenName. Returns true if the request was sent
    /// to a live handle.
    bool setOutputMode(const QString& screenName, Mode mode);

    /// Request power @p on for every output with a live handle. Returns true
    /// if at least one request was sent.
    Q_INVOKABLE bool setAllOutputsPower(bool on);

Q_SIGNALS:
    void availableChanged(bool available);
    void outputsChanged();
    void outputPowerChanged(const QString& screenName, bool on);
    void outputFailed(const QString& screenName);

private:
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
