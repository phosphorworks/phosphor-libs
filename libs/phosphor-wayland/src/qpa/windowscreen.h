// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QGuiApplication>
#include <QScreen>
#include <QWindow>
// Private Qt GUI: Qt has no public API that moves a window to a screen and keeps its platform window.
#include <qpa/qwindowsysteminterface.h>

namespace PhosphorWayland {

/// Whether @p screen still is an output of the desktop. When an output goes away, Qt shows its windows on the primary
/// screen before it deletes the QScreen (QWindowSystemInterface::handleScreenRemoved). A QPointer still names the old
/// screen then, but the list of the screens does not.
[[nodiscard]] inline bool isConnectedScreen(QScreen* screen)
{
    return screen && QGuiApplication::screens().contains(screen);
}

/// Tell Qt that @p window is on @p screen, as QWaylandWindow does when a surface enters an output.
///
/// QWindow::create() moves a window to the screen that holds the center of its geometry
/// (QWindowPrivate::screenForGeometry). A window that has only a screen, and no position, thus moves to the
/// screen at 0,0. The compositor puts a layer or lock surface on the output that the surface requests, so the
/// position says nothing about the output here. Without this call, the scale and the position of the window
/// come from the wrong screen until the first frame.
inline void syncWindowScreen(QWindow* window, QScreen* screen)
{
    if (window && screen && window->screen() != screen) {
        QWindowSystemInterface::handleWindowScreenChanged<QWindowSystemInterface::SynchronousDelivery>(window, screen);
    }
}

} // namespace PhosphorWayland
