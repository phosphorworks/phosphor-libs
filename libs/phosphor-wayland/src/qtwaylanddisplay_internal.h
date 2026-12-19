// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QCoreApplication>
#include <QGuiApplication>
// Private Qt Wayland: no public API gives Qt's QWaylandDisplay, which carries
// the connection, its round trip and its reconnect signal.
#include <QtWaylandClient/private/qwaylanddisplay_p.h>
#include <QtWaylandClient/private/qwaylandintegration_p.h>

namespace PhosphorWayland {

/// Qt's Wayland display. Null without a QGuiApplication, or when the process
/// does not run on Qt's Wayland platform.
inline QtWaylandClient::QWaylandDisplay* qtWaylandDisplay()
{
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        return nullptr;
    }
    auto* integration = QtWaylandClient::QWaylandIntegration::instance();
    return integration ? integration->display() : nullptr;
}

} // namespace PhosphorWayland
