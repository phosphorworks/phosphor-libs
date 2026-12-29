// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorSurfaces/phosphorsurfaces_export.h>

#include <QByteArrayList>
#include <QString>
#include <QVersionNumber>

#include <functional>

QT_BEGIN_NAMESPACE
class QQmlEngine;
class QVulkanInstance;
QT_END_NAMESPACE

namespace PhosphorLayer {
class SurfaceFactory;
}

namespace PhosphorSurfaces {

struct PHOSPHORSURFACES_EXPORT SurfaceManagerConfig
{
    PhosphorLayer::SurfaceFactory* surfaceFactory = nullptr;

    std::function<void(QQmlEngine&)> engineConfigurator;

    QString pipelineCachePath;

    // Caller-owned Vulkan instance. When non-null, every window created by
    // SurfaceManager will have setVulkanInstance() called with this pointer.
    // When null and the active Qt graphics API is Vulkan, SurfaceManager
    // creates and owns a fallback instance internally.
    QVulkanInstance* vulkanInstance = nullptr;

    // Vulkan API version for the fallback instance (only used when
    // vulkanInstance is null and the graphics API is Vulkan).
    QVersionNumber vulkanApiVersion = QVersionNumber(1, 1);

    // Extra Vulkan device extensions to request on every window's QRhi device
    // (via QQuickGraphicsConfiguration::setDeviceExtensions). Qt enables only
    // those the physical device actually supports, so listing an unsupported
    // one is harmless. Empty by default; callers that import external buffers
    // (e.g. dma-buf window thumbnails) populate it with the import extensions.
    QByteArrayList vulkanDeviceExtensions;

    // Render every window of this manager through one graphics device (one
    // QRhi). By default Qt Quick gives each window a QRhi of its own, and each
    // QRhi allocates its own device memory pools. A device with almost nothing
    // in it still holds several pool blocks, so every window adds a fixed
    // amount of GPU memory, whatever its size. With this set, the manager
    // creates one QRhi when it configures its first window, and every window
    // that it configures renders through it. The QRhi lives until the manager
    // is destroyed, after the windows that use it.
    //
    // One QRhi must stay on one thread, so this needs the basic render loop,
    // which renders every window on the GUI thread. The application sets
    // QSG_RENDER_LOOP=basic before it constructs QGuiApplication. With any
    // other render loop the manager logs a warning and does not share.
    // Sharing works with the Vulkan and the Null graphics APIs. With another
    // API the manager logs a warning, and each window gets its own device.
    //
    // pipelineCachePath then seeds and saves the pipeline cache of the shared
    // QRhi, in place of the per-window cache of each window.
    bool shareGraphicsDevice = false;

    // Maximum number of attempts to recreate the shared QRhi after device loss.
    // The first attempt runs right after teardown, and later attempts wait with
    // exponential backoff. A value of 0 disables automatic retries and reports
    // recovery failure at once.
    int deviceLossMaxAttempts = 5;

    // Delay in milliseconds before the first backoff retry after device loss.
    // Each later retry doubles the delay, up to deviceLossMaxBackoffMs.
    int deviceLossInitialBackoffMs = 100;

    // Maximum delay in milliseconds between device-loss recovery attempts.
    int deviceLossMaxBackoffMs = 4000;
};

} // namespace PhosphorSurfaces
