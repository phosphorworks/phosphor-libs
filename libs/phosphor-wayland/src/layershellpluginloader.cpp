// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorWayland/LayerShellPluginLoader.h"

#include "layershellpluginloader_internal.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QString>

#include <optional>
#include <utility>

namespace PhosphorWayland {

namespace {

constexpr const char* ShellIntegrationVariable = "QT_WAYLAND_SHELL_INTEGRATION";
constexpr const char* PluginKey = "phosphorwayland";

/// What the variable held before this library set it.
struct InheritedVariable
{
    bool replaced = false;
    /// Without a value when the variable was not set, which an empty value is not.
    std::optional<QByteArray> value;
};

InheritedVariable& inheritedVariable()
{
    static InheritedVariable inherited;
    return inherited;
}

/// True when there is a Wayland connection to make.
bool hasWaylandConnection()
{
    // WAYLAND_DISPLAY proves a compositor is actually running. We do NOT fall
    // back to XDG_SESSION_TYPE because it can be "wayland" on systemd machines
    // even in SSH sessions or before the compositor starts, and XDG_RUNTIME_DIR
    // is always set on systemd, so that combination is too permissive.
    //
    // WAYLAND_SOCKET admits on its own: it is a connected fd the
    // compositor handed this process, and libwayland's wl_display_connect,
    // which Qt's wayland platform calls, takes it ahead of WAYLAND_DISPLAY
    // and any socket path. A process given only WAYLAND_SOCKET has a live
    // compositor with no display name or socket to show for it, so it
    // passes none of the checks below.
    if (!qEnvironmentVariableIsEmpty("WAYLAND_SOCKET") || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        return true;
    }
    // Fallback: some compositors (e.g. COSMIC) or systemd socket-activation
    // setups may not set WAYLAND_DISPLAY, but the socket still exists.
    // Compositors may use any socket name. We check the two most common
    // defaults (wayland-0, and wayland-1 for nested sessions).
    const QByteArray runtimeDir = qgetenv("XDG_RUNTIME_DIR");
    if (runtimeDir.isEmpty()) {
        return false;
    }
    const QString runtimePath = QString::fromUtf8(runtimeDir);
    return QFile::exists(runtimePath + QStringLiteral("/wayland-0"))
        || QFile::exists(runtimePath + QStringLiteral("/wayland-1"));
}

/// The platform that Qt started, or an empty text before QGuiApplication.
QString startedPlatform()
{
    // Without an application, the name is the default one of Qt. With a plain
    // QCoreApplication, it is empty.
    return QCoreApplication::instance() ? QGuiApplication::platformName() : QString();
}

/// Runs inside the application constructor, after Qt created and initialized
/// its platform. The Wayland platform reads the variable once, as it
/// initializes (QWaylandDisplay::initialize()). Another platform never reads it.
void restoreAfterPlatformStart()
{
    const QString platform = startedPlatform();
    // With this variable, the Wayland platform reads the other one at its first
    // window instead. LayerShellIntegration::create() restores it then.
    const bool isReadLater = qEnvironmentVariableIntValue("QT_WAYLAND_DONT_CHECK_SHELL_INTEGRATION") != 0
        && platform.startsWith(QLatin1String("wayland"));
    if (!platform.isEmpty() && !isReadLater) {
        restoreShellIntegrationVariable();
    }
}

} // namespace

void registerLayerShellPlugin()
{
    if (const QString plugins = bundledPluginDirectory(); !plugins.isEmpty()) {
        QCoreApplication::addLibraryPath(plugins);
    }
    if (!qEnvironmentVariableIsEmpty(ShellIntegrationVariable) || !startedPlatform().isEmpty()
        || !hasWaylandConnection()) {
        return;
    }
    InheritedVariable& inherited = inheritedVariable();
    inherited.replaced = true;
    inherited.value = qEnvironmentVariableIsSet(ShellIntegrationVariable)
        ? std::optional<QByteArray>(qgetenv(ShellIntegrationVariable))
        : std::nullopt;
    qputenv(ShellIntegrationVariable, PluginKey);
    // Qt keeps the routine and runs it for each application object, so add it once.
    [[maybe_unused]] static const bool added = [] {
        qAddPreRoutine(&restoreAfterPlatformStart);
        return true;
    }();
}

void restoreShellIntegrationVariable()
{
    InheritedVariable& inherited = inheritedVariable();
    if (!std::exchange(inherited.replaced, false)) {
        return;
    }
    const std::optional<QByteArray> value = std::exchange(inherited.value, std::nullopt);
    if (qgetenv(ShellIntegrationVariable) != PluginKey) {
        return;
    }
    if (value) {
        qputenv(ShellIntegrationVariable, *value);
    } else {
        qunsetenv(ShellIntegrationVariable);
    }
}

} // namespace PhosphorWayland
