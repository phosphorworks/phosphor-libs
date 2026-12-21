// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <PhosphorWayland/ExtImageCaptureSource.h>
#include <PhosphorWayland/ShmBuffer.h>

#include <QFlags>
#include <QList>
#include <QMap>
#include <QObject>
#include <QRect>
#include <QSize>

#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <optional>

struct ext_image_capture_source_v1;
struct wl_buffer;
struct wl_display;
struct wl_shm;

namespace PhosphorWayland {

class ExtImageCopyCaptureManager;
class ExtImageCopyCaptureSession;

/**
 * @brief Single capture frame owned by `ext_image_copy_capture_frame_v1`.
 *
 * Attach a buffer (either an ShmBuffer or an arbitrary `wl_buffer*` such as a
 * DMA-BUF buffer), optionally mark client-side damage, and call capture().
 *
 * When `ready` or `failed` arrives, this wrapper destroys the underlying
 * Wayland frame proxy before emitting the signal. Slots can therefore call
 * `ExtImageCopyCaptureSession::createFrame()` immediately without triggering
 * the protocol `duplicate_frame` error.
 *
 * Threading: call every method on the thread that dispatches the Wayland
 * display.
 */
class PHOSPHORWAYLAND_EXPORT ExtImageCopyCaptureFrame : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ExtImageCopyCaptureFrame)

public:
    /// Buffer transform applied by the compositor (`wl_output.transform`).
    enum class BufferTransform : uint32_t {
        Normal = 0,
        Rotated90 = 1,
        Rotated180 = 2,
        Rotated270 = 3,
        Flipped = 4,
        Flipped90 = 5,
        Flipped180 = 6,
        Flipped270 = 7,
    };
    Q_ENUM(BufferTransform)

    /// Reason reported by `ext_image_copy_capture_frame_v1.failed`.
    enum class FailureReason : uint32_t {
        Unknown = 0,
        BufferConstraints = 1,
        Stopped = 2,
    };
    Q_ENUM(FailureReason)

    /// Monotonic presentation timestamp reported before `ready`.
    struct PresentationTime
    {
        uint64_t seconds = 0;
        uint32_t nanoseconds = 0;

        [[nodiscard]] bool operator==(const PresentationTime&) const = default;
    };

    ~ExtImageCopyCaptureFrame() override;

    /// True once `capture()` has been sent for this frame.
    [[nodiscard]] bool isCaptured() const;

    /// True once the compositor has delivered either `ready` or `failed`.
    [[nodiscard]] bool isFinished() const;

    /// True when the frame completed with `ready`.
    [[nodiscard]] bool isReady() const;

    /// Transform reported by the compositor before `ready`. Defaults to Normal.
    [[nodiscard]] BufferTransform transform() const;

    /// Presentation timestamp reported before `ready`, if any.
    [[nodiscard]] std::optional<PresentationTime> presentationTime() const;

    /// Damaged regions in buffer pixel coordinates reported before `ready`.
    [[nodiscard]] QList<QRect> damageRects() const;

    /// Failure reason when the frame ended with `failed`, else `std::nullopt`.
    [[nodiscard]] std::optional<FailureReason> failureReason() const;

    /// Attach any `wl_buffer` (SHM or DMA-BUF) to this frame.
    /// Returns false if @p buffer is null, capture was already sent, or the
    /// frame has already finished.
    bool attachBuffer(struct wl_buffer* buffer);

    /// Attach @p buffer to this frame. Returns false if @p buffer is invalid.
    bool attachBuffer(const ShmBuffer& buffer);

    /// Mark @p rect (in buffer pixel coordinates) as damaged since the last
    /// capture into this buffer. Rejects negative origins or non-positive sizes.
    bool damageBuffer(const QRect& rect);

    /// Overload taking explicit origin and size in buffer pixel coordinates.
    bool damageBuffer(int x, int y, int width, int height);

    /// Submit the capture request to the compositor.
    /// Returns false if no buffer is attached, capture was already sent, or the
    /// frame has already finished.
    bool capture();

Q_SIGNALS:
    void ready();
    void failed(PhosphorWayland::ExtImageCopyCaptureFrame::FailureReason reason);

private:
    friend class ExtImageCopyCaptureSession;
    class Private;
    explicit ExtImageCopyCaptureFrame(std::unique_ptr<Private> p);
    std::unique_ptr<Private> d;
};

/**
 * @brief Active capture session wrapping `ext_image_copy_capture_session_v1`.
 *
 * Negotiates buffer constraints (`bufferSize`, `shmFormats`, `dmabufDevice`,
 * `dmabufFormats`) atomically on each `done` event, creates frames one at a
 * time, and reports session termination through `stopped`.
 *
 * Threading: call every method on the thread that dispatches the Wayland
 * display.
 */
class PHOSPHORWAYLAND_EXPORT ExtImageCopyCaptureSession : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ExtImageCopyCaptureSession)
    Q_PROPERTY(QSize bufferSize READ bufferSize NOTIFY constraintsChanged FINAL)
    Q_PROPERTY(bool constraintsReady READ isConstraintsReady NOTIFY constraintsReadyChanged FINAL)
    Q_PROPERTY(bool stopped READ isStopped NOTIFY stoppedChanged FINAL)

public:
    using DmabufFormatMap = QMap<uint32_t, QList<uint64_t>>;

    ~ExtImageCopyCaptureSession() override;

    /// Required buffer dimensions in pixels from the latest committed constraints.
    [[nodiscard]] QSize bufferSize() const;

    /// Supported `wl_shm_format` values from the latest committed constraints.
    [[nodiscard]] QList<uint32_t> shmFormats() const;

    /// Target DRM device `dev_t` for DMA-BUF allocation, if advertised.
    [[nodiscard]] std::optional<dev_t> dmabufDevice() const;

    /// Supported DMA-BUF DRM fourcc codes mapped to their modifier lists.
    [[nodiscard]] DmabufFormatMap dmabufFormats() const;

    /// True once the compositor has sent at least one constraint `done` batch.
    [[nodiscard]] bool isConstraintsReady() const;

    /// True once the compositor has sent `stopped` or the connection closed.
    [[nodiscard]] bool isStopped() const;

    /// True while a frame created by this session still owns a live proxy.
    [[nodiscard]] bool hasActiveFrame() const;

    /// Create a capture frame for this session.
    /// Returns null when the session is stopped or already has an active frame.
    [[nodiscard]] std::unique_ptr<ExtImageCopyCaptureFrame> createFrame();

    /// Allocate an ShmBuffer matching the latest `bufferSize()` and the best
    /// `QImage`-compatible format in `shmFormats()`. Returns an invalid buffer
    /// when constraints are not ready, `wl_shm` is unavailable, or no format matches.
    [[nodiscard]] ShmBuffer createShmBuffer() const;

    /// Allocate an ShmBuffer matching the latest `bufferSize()` and @p wlShmFormat.
    [[nodiscard]] ShmBuffer createShmBuffer(uint32_t wlShmFormat) const;

Q_SIGNALS:
    void constraintsReadyChanged(bool ready);
    void constraintsChanged();
    void stoppedChanged();
    void stopped();

private:
    friend class ExtImageCopyCaptureFrame;
    friend class ExtImageCopyCaptureManager;
    class Private;
    explicit ExtImageCopyCaptureSession(std::unique_ptr<Private> p);
    std::unique_ptr<Private> d;
};

/**
 * @brief Client-side wrapper around `ext_image_copy_capture_manager_v1`.
 *
 * Binds `ext_image_copy_capture_manager_v1` and `wl_shm` on Qt's active Wayland
 * display or an explicit `wl_display`, and creates capture sessions for any
 * ExtImageCaptureSource.
 *
 * Threading: call every method on the thread that dispatches the Wayland
 * display (the GUI thread for Qt's display).
 */
class PHOSPHORWAYLAND_EXPORT ExtImageCopyCaptureManager : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ExtImageCopyCaptureManager)
    Q_PROPERTY(bool available READ isAvailable NOTIFY availableChanged FINAL)

public:
    enum class Option : uint32_t {
        None = 0,
        PaintCursors = 1u << 0,
    };
    Q_DECLARE_FLAGS(Options, Option)
    Q_FLAG(Options)

    /// Connect to Qt's active Wayland display. Stays inert without Wayland.
    explicit ExtImageCopyCaptureManager(QObject* parent = nullptr);

    /// Connect to an explicit Wayland display. A null display stays inert.
    explicit ExtImageCopyCaptureManager(struct wl_display* display, QObject* parent = nullptr);

    ~ExtImageCopyCaptureManager() override;

    /// True while `ext_image_copy_capture_manager_v1` is bound.
    [[nodiscard]] bool isAvailable() const;

    /// True while `wl_shm` is bound on this manager's Wayland display.
    [[nodiscard]] bool hasShm() const;

    /// Underlying `wl_shm` proxy bound on this display, or null when unavailable.
    [[nodiscard]] struct wl_shm* shm() const;

    /// Allocate a tracked ShmBuffer using this manager's `wl_shm` binding.
    [[nodiscard]] ShmBuffer createShmBuffer(const QSize& size, uint32_t wlShmFormat) const;

    /// Start a capture session for @p source with @p options.
    /// Returns null if the manager is unavailable, @p source is invalid, or
    /// @p source belongs to a different Wayland display.
    [[nodiscard]] std::unique_ptr<ExtImageCopyCaptureSession> createSession(const ExtImageCaptureSource& source,
                                                                            Options options = Option::None);

    /// Start a capture session for a raw `ext_image_capture_source_v1` proxy on
    /// this manager's Wayland display.
    [[nodiscard]] std::unique_ptr<ExtImageCopyCaptureSession> createSession(struct ext_image_capture_source_v1* source,
                                                                            Options options = Option::None);

Q_SIGNALS:
    void availableChanged(bool available);

private:
    friend void abandonCaptureManagerConnection(ExtImageCopyCaptureManager& manager, bool notify);
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland

Q_DECLARE_OPERATORS_FOR_FLAGS(PhosphorWayland::ExtImageCopyCaptureManager::Options)
Q_DECLARE_METATYPE(PhosphorWayland::ExtImageCopyCaptureFrame::BufferTransform)
Q_DECLARE_METATYPE(PhosphorWayland::ExtImageCopyCaptureFrame::FailureReason)
