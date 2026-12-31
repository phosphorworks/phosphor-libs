// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QString>

namespace PhosphorWayland {

/// The plugin directory that sits beside this library, when an app embeds the
/// libraries (phosphor-libs' PHOSPHOR_EMBED_APP) or runs from its build
/// tree: <library directory>/plugins, which holds wayland-shell-integration/.
/// Empty for a developer install, whose plugin is in Qt's own plugin directory.
PHOSPHORWAYLAND_EXPORT QString bundledPluginDirectory();

/// Call before QGuiApplication to register the phosphorwayland QPA plugin.
/// Lightweight header: does not pull in Qt Wayland private headers.
/// Adds bundledPluginDirectory() to Qt's library paths, so an app that embeds
/// the libraries, or runs from its build tree, finds the plugin beside them.
/// Respects any existing QT_WAYLAND_SHELL_INTEGRATION value (e.g. for debugging).
/// Only sets the env var when there is a Wayland connection to make: WAYLAND_SOCKET
/// is set, WAYLAND_DISPLAY is set, or a wayland-0 or wayland-1 socket exists in
/// XDG_RUNTIME_DIR.
///
/// The variable is for Qt in this process only. Another Qt program that starts with it does not find the plugin, and
/// stops or falls back to X11. The library puts the value of the session back (or removes the variable) before the
/// QGuiApplication constructor returns, so each program that the app starts gets the environment that the app got. With
/// QT_WAYLAND_DONT_CHECK_SHELL_INTEGRATION, Qt reads the variable at the first window, and the library restores it
/// then. A call after QGuiApplication sets nothing.
///
/// The call is for the next application object only, because Qt drops the added library paths with each one. So make no
/// QCoreApplication between this call and QGuiApplication, and call the function again before a second QGuiApplication.
///
/// Note: if the application is started before the compositor sets WAYLAND_DISPLAY
/// (e.g. early systemd unit ordering), this will not register the plugin and
/// windows will fall back to xdg_toplevel. Ensure the application's systemd unit
/// has After=graphical-session.target or equivalent to guarantee the compositor
/// is running before the application starts.
PHOSPHORWAYLAND_EXPORT void registerLayerShellPlugin();

} // namespace PhosphorWayland
