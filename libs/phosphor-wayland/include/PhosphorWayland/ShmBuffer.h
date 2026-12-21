// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QImage>
#include <QList>
#include <QSize>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

struct wl_buffer;
struct wl_shm;

namespace PhosphorWayland {

struct WaylandConnectionState;

/**
 * @brief Move-only RAII owner of a `wl_shm` shared-memory buffer.
 *
 * Allocates a sealed `memfd` backing store, maps it into memory, and creates a
 * `wl_buffer` through `wl_shm`. Designed for `ext-image-copy-capture-v1` SHM
 * readback and general Wayland software buffer operations.
 */
class PHOSPHORWAYLAND_EXPORT ShmBuffer
{
public:
    ShmBuffer();
    ~ShmBuffer();

    ShmBuffer(const ShmBuffer&) = delete;
    ShmBuffer& operator=(const ShmBuffer&) = delete;

    ShmBuffer(ShmBuffer&& other) noexcept;
    ShmBuffer& operator=(ShmBuffer&& other) noexcept;

    /// Allocate a shared-memory buffer on @p shm with @p size and @p wlShmFormat.
    /// Returns an invalid ShmBuffer when arguments are invalid, @p wlShmFormat
    /// is unsupported, or allocation fails.
    [[nodiscard]] static ShmBuffer create(struct wl_shm* shm, const QSize& size, uint32_t wlShmFormat);

    /// Map a `wl_shm_format` value to the matching `QImage::Format`, or
    /// `QImage::Format_Invalid` when no direct mapping exists.
    [[nodiscard]] static QImage::Format qImageFormatForShmFormat(uint32_t wlShmFormat) noexcept;

    /// Pick the best `wl_shm_format` from @p supportedFormats that has a direct
    /// `QImage::Format` mapping. Prefers ARGB8888, XRGB8888, ABGR8888, XBGR8888.
    [[nodiscard]] static std::optional<uint32_t> choosePreferredShmFormat(const QList<uint32_t>& supportedFormats);

    /// True while this object owns a mapped backing store and a live `wl_buffer`
    /// on an open Wayland connection. Becomes false when the connection closes,
    /// while `data()`, `imageView()`, and `copyToImage()` still read captured
    /// pixels until `reset()` or destruction.
    [[nodiscard]] bool isValid() const noexcept;
    explicit operator bool() const noexcept
    {
        return isValid();
    }

    /// Underlying `wl_buffer` proxy, or null when invalid or connection closed.
    [[nodiscard]] struct wl_buffer* rawBuffer() const noexcept;

    [[nodiscard]] QSize size() const noexcept;
    [[nodiscard]] int width() const noexcept;
    [[nodiscard]] int height() const noexcept;
    [[nodiscard]] int stride() const noexcept;
    [[nodiscard]] std::size_t byteSize() const noexcept;
    [[nodiscard]] uint32_t shmFormat() const noexcept;
    [[nodiscard]] QImage::Format qImageFormat() const noexcept;

    [[nodiscard]] uint8_t* data() noexcept;
    [[nodiscard]] const uint8_t* data() const noexcept;

    /// Read-only zero-copy QImage view over the mapped memory.
    /// Reads share memory directly and mutations detach on write. Valid only
    /// while this ShmBuffer stays alive and the compositor does not write to it.
    [[nodiscard]] QImage imageView() const;

    /// Deep-copied QImage independent of this ShmBuffer's lifetime.
    [[nodiscard]] QImage copyToImage() const;

    /// Destroy the `wl_buffer` and unmap the backing store immediately. Idempotent.
    void reset();

private:
    friend ShmBuffer createTrackedShmBuffer(struct wl_shm* shm, const QSize& size, uint32_t wlShmFormat,
                                            std::shared_ptr<WaylandConnectionState> connection);
    friend std::shared_ptr<WaylandConnectionState> shmBufferConnection(const ShmBuffer& buffer);

    struct Private;
    explicit ShmBuffer(std::unique_ptr<Private> p);
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
