// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/ShmBuffer.h>

#include "waylandconnectionstate_internal.h"

#include <QLoggingCategory>
#include <QtEndian>

#include <wayland-client-protocol.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

Q_LOGGING_CATEGORY(lcShmBuffer, "phosphorwayland.shmbuffer")

namespace PhosphorWayland {

namespace {

int bytesPerPixelForShmFormat(uint32_t fmt) noexcept
{
    switch (fmt) {
    case WL_SHM_FORMAT_ARGB8888:
    case WL_SHM_FORMAT_XRGB8888:
    case WL_SHM_FORMAT_ABGR8888:
    case WL_SHM_FORMAT_XBGR8888:
    case WL_SHM_FORMAT_RGBA8888:
    case WL_SHM_FORMAT_RGBX8888:
    case WL_SHM_FORMAT_BGRA8888:
    case WL_SHM_FORMAT_BGRX8888:
    case WL_SHM_FORMAT_XRGB2101010:
    case WL_SHM_FORMAT_ARGB2101010:
    case WL_SHM_FORMAT_XBGR2101010:
    case WL_SHM_FORMAT_ABGR2101010:
        return 4;
    case WL_SHM_FORMAT_RGB888:
    case WL_SHM_FORMAT_BGR888:
        return 3;
    case WL_SHM_FORMAT_RGB565:
        return 2;
    default:
        return 0;
    }
}

int createSealedShmFd(std::size_t byteSize)
{
    bool sealingAllowed = true;
    int fd = memfd_create("phosphor-wayland-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 && errno == EINVAL) {
        sealingAllowed = false;
        fd = memfd_create("phosphor-wayland-shm", MFD_CLOEXEC);
    }
    if (fd < 0) {
        qCWarning(lcShmBuffer) << "memfd_create failed:" << std::strerror(errno);
        return -1;
    }

    int rc = 0;
    do {
        rc = ftruncate(fd, static_cast<off_t>(byteSize));
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
        qCWarning(lcShmBuffer) << "ftruncate failed:" << std::strerror(errno);
        close(fd);
        return -1;
    }

    if (sealingAllowed) {
        // Prevent accidental truncation while the compositor maps the fd.
        if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) {
            qCDebug(lcShmBuffer) << "F_ADD_SEALS(F_SEAL_SHRINK) failed:" << std::strerror(errno);
        }
    }
    return fd;
}

} // namespace

struct ShmBuffer::Private
{
    std::shared_ptr<WaylandConnectionState> connection;
    struct wl_buffer* buffer = nullptr;
    uint8_t* data = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;
    std::size_t byteSize = 0;
    uint32_t shmFormat = 0;
    QImage::Format imageFormat = QImage::Format_Invalid;

    ~Private()
    {
        release();
    }

    void release() noexcept
    {
        if (buffer) {
            if (!connection || !connection->closed) {
                wl_buffer_destroy(buffer);
                if (connection) {
                    connection->flush();
                }
            }
            buffer = nullptr;
        }
        if (data) {
            munmap(data, byteSize);
            data = nullptr;
        }
        width = 0;
        height = 0;
        stride = 0;
        byteSize = 0;
        shmFormat = 0;
        imageFormat = QImage::Format_Invalid;
        connection.reset();
    }
};

ShmBuffer createTrackedShmBuffer(struct wl_shm* shm, const QSize& size, uint32_t wlShmFormat,
                                 std::shared_ptr<WaylandConnectionState> connection)
{
    if (!shm || !size.isValid() || size.width() <= 0 || size.height() <= 0) {
        return {};
    }
    if (connection && connection->closed) {
        return {};
    }

    const int bpp = bytesPerPixelForShmFormat(wlShmFormat);
    if (bpp <= 0) {
        qCWarning(lcShmBuffer) << "Unsupported wl_shm format:" << wlShmFormat;
        return {};
    }

    const int64_t width = size.width();
    const int64_t height = size.height();
    const int64_t rawStride64 = width * bpp;
    if (rawStride64 <= 0 || rawStride64 > std::numeric_limits<int32_t>::max() - 3) {
        qCWarning(lcShmBuffer) << "SHM stride overflow for size" << size;
        return {};
    }
    const int64_t stride64 = (rawStride64 + 3) & ~int64_t{3};
    const int64_t byteSize64 = stride64 * height;
    if (byteSize64 <= 0 || byteSize64 > std::numeric_limits<int32_t>::max()) {
        qCWarning(lcShmBuffer) << "SHM byte size overflow for size" << size;
        return {};
    }

    const int stride = static_cast<int>(stride64);
    const std::size_t byteSize = static_cast<std::size_t>(byteSize64);
    const int fd = createSealedShmFd(byteSize);
    if (fd < 0) {
        return {};
    }

    void* mapped = mmap(nullptr, byteSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        qCWarning(lcShmBuffer) << "mmap failed:" << std::strerror(errno);
        close(fd);
        return {};
    }

    struct wl_shm_pool* pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(byteSize));
    close(fd);
    if (!pool) {
        qCWarning(lcShmBuffer) << "wl_shm_create_pool failed";
        munmap(mapped, byteSize);
        return {};
    }

    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, size.width(), size.height(), stride, wlShmFormat);
    wl_shm_pool_destroy(pool);
    if (!buffer) {
        qCWarning(lcShmBuffer) << "wl_shm_pool_create_buffer failed";
        munmap(mapped, byteSize);
        return {};
    }

    auto priv = std::make_unique<ShmBuffer::Private>();
    priv->connection = std::move(connection);
    priv->buffer = buffer;
    priv->data = static_cast<uint8_t*>(mapped);
    priv->width = size.width();
    priv->height = size.height();
    priv->stride = stride;
    priv->byteSize = byteSize;
    priv->shmFormat = wlShmFormat;
    priv->imageFormat = ShmBuffer::qImageFormatForShmFormat(wlShmFormat);
    return ShmBuffer(std::move(priv));
}

std::shared_ptr<WaylandConnectionState> shmBufferConnection(const ShmBuffer& buffer)
{
    return buffer.d ? buffer.d->connection : nullptr;
}

ShmBuffer::ShmBuffer() = default;

ShmBuffer::ShmBuffer(std::unique_ptr<Private> p)
    : d(std::move(p))
{
}

ShmBuffer::~ShmBuffer() = default;

ShmBuffer::ShmBuffer(ShmBuffer&& other) noexcept = default;

ShmBuffer& ShmBuffer::operator=(ShmBuffer&& other) noexcept = default;

ShmBuffer ShmBuffer::create(struct wl_shm* shm, const QSize& size, uint32_t wlShmFormat)
{
    return createTrackedShmBuffer(shm, size, wlShmFormat, nullptr);
}

QImage::Format ShmBuffer::qImageFormatForShmFormat(uint32_t wlShmFormat) noexcept
{
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    switch (wlShmFormat) {
    case WL_SHM_FORMAT_ARGB8888:
        return QImage::Format_ARGB32_Premultiplied;
    case WL_SHM_FORMAT_XRGB8888:
        return QImage::Format_RGB32;
    case WL_SHM_FORMAT_ABGR8888:
        return QImage::Format_RGBA8888_Premultiplied;
    case WL_SHM_FORMAT_XBGR8888:
        return QImage::Format_RGBX8888;
    case WL_SHM_FORMAT_XRGB2101010:
        return QImage::Format_RGB30;
    case WL_SHM_FORMAT_ARGB2101010:
        return QImage::Format_A2RGB30_Premultiplied;
    case WL_SHM_FORMAT_XBGR2101010:
        return QImage::Format_BGR30;
    case WL_SHM_FORMAT_ABGR2101010:
        return QImage::Format_A2BGR30_Premultiplied;
    case WL_SHM_FORMAT_RGB565:
        return QImage::Format_RGB16;
    case WL_SHM_FORMAT_BGR888:
        return QImage::Format_RGB888;
    case WL_SHM_FORMAT_RGB888:
        return QImage::Format_BGR888;
    default:
        return QImage::Format_Invalid;
    }
#else
    (void)wlShmFormat;
    return QImage::Format_Invalid;
#endif
}

std::optional<uint32_t> ShmBuffer::choosePreferredShmFormat(const QList<uint32_t>& supportedFormats)
{
    static constexpr std::array<uint32_t, 4> kPreferredFormats = {
        WL_SHM_FORMAT_ARGB8888,
        WL_SHM_FORMAT_XRGB8888,
        WL_SHM_FORMAT_ABGR8888,
        WL_SHM_FORMAT_XBGR8888,
    };
    for (const uint32_t preferred : kPreferredFormats) {
        if (supportedFormats.contains(preferred)) {
            return preferred;
        }
    }
    for (const uint32_t fmt : supportedFormats) {
        if (qImageFormatForShmFormat(fmt) != QImage::Format_Invalid) {
            return fmt;
        }
    }
    return std::nullopt;
}

bool ShmBuffer::isValid() const noexcept
{
    return d && d->buffer != nullptr && d->data != nullptr && (!d->connection || !d->connection->closed);
}

struct wl_buffer* ShmBuffer::rawBuffer() const noexcept
{
    return isValid() ? d->buffer : nullptr;
}

QSize ShmBuffer::size() const noexcept
{
    return d ? QSize(d->width, d->height) : QSize();
}

int ShmBuffer::width() const noexcept
{
    return d ? d->width : 0;
}

int ShmBuffer::height() const noexcept
{
    return d ? d->height : 0;
}

int ShmBuffer::stride() const noexcept
{
    return d ? d->stride : 0;
}

std::size_t ShmBuffer::byteSize() const noexcept
{
    return d ? d->byteSize : 0;
}

uint32_t ShmBuffer::shmFormat() const noexcept
{
    return d ? d->shmFormat : 0;
}

QImage::Format ShmBuffer::qImageFormat() const noexcept
{
    return d ? d->imageFormat : QImage::Format_Invalid;
}

uint8_t* ShmBuffer::data() noexcept
{
    return d ? d->data : nullptr;
}

const uint8_t* ShmBuffer::data() const noexcept
{
    return d ? d->data : nullptr;
}

QImage ShmBuffer::imageView() const
{
    if (!d || !d->data || d->width <= 0 || d->height <= 0 || d->stride <= 0
        || d->imageFormat == QImage::Format_Invalid) {
        return {};
    }
    return QImage(static_cast<const uchar*>(d->data), d->width, d->height, d->stride, d->imageFormat);
}

QImage ShmBuffer::copyToImage() const
{
    const QImage view = imageView();
    return view.isNull() ? QImage() : view.copy();
}

void ShmBuffer::reset()
{
    d.reset();
}

} // namespace PhosphorWayland
