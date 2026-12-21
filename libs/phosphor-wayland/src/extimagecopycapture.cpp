// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/ExtImageCopyCapture.h>

#include "qpa/ext_image_copy_capture_protocol.h"
#include "qtwaylanddisplay_internal.h"
#include "waylandconnectionstate_internal.h"

#include <QLoggingCategory>
#include <QPointer>
#include <QThread>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

Q_LOGGING_CATEGORY(lcExtImageCopyCapture, "phosphorwayland.extimagecopycapture")

namespace PhosphorWayland {

namespace {

constexpr uint32_t kMaxCaptureManagerVersion = 1;
#ifdef WL_SHM_RELEASE_SINCE_VERSION
constexpr uint32_t kMaxShmVersion = WL_SHM_RELEASE_SINCE_VERSION;
#else
constexpr uint32_t kMaxShmVersion = 1;
#endif
constexpr uint32_t kMaxNanosecondsPerSecond = 1'000'000'000u;

struct AdvertisedGlobal
{
    uint32_t name = 0;
    uint32_t version = 0;
};

struct ShmBinding
{
    std::shared_ptr<WaylandConnectionState> connection;
    struct wl_shm* shm = nullptr;
    uint32_t globalName = 0;
    uint32_t boundVersion = 0;

    ~ShmBinding()
    {
        destroy();
    }

    void destroy() noexcept
    {
        if (!shm) {
            return;
        }
        if (!connection || !connection->closed) {
#ifdef WL_SHM_RELEASE_SINCE_VERSION
            if (boundVersion >= WL_SHM_RELEASE_SINCE_VERSION) {
                wl_shm_release(shm);
            } else {
                wl_shm_destroy(shm);
            }
#else
            wl_shm_destroy(shm);
#endif
            if (connection) {
                connection->flush();
            }
        }
        shm = nullptr;
        globalName = 0;
        boundVersion = 0;
    }
};

ExtImageCopyCaptureFrame::FailureReason mapFailureReason(uint32_t rawReason)
{
    switch (rawReason) {
    case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN:
        return ExtImageCopyCaptureFrame::FailureReason::Unknown;
    case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS:
        return ExtImageCopyCaptureFrame::FailureReason::BufferConstraints;
    case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED:
        return ExtImageCopyCaptureFrame::FailureReason::Stopped;
    default:
        qCWarning(lcExtImageCopyCapture) << "Unknown ext_image_copy_capture_frame_v1 failure reason:" << rawReason;
        return ExtImageCopyCaptureFrame::FailureReason::Unknown;
    }
}

} // namespace

// =====================================================================
// ExtImageCopyCaptureFrame::Private
// =====================================================================

class ExtImageCopyCaptureFrame::Private
{
public:
    ExtImageCopyCaptureFrame* owner = nullptr;
    QPointer<ExtImageCopyCaptureSession> session;
    std::shared_ptr<WaylandConnectionState> connection;
    WaylandConnectionState::CloseToken closeToken = 0;
    struct ext_image_copy_capture_frame_v1* frameProxy = nullptr;

    bool hasBuffer = false;
    bool captured = false;
    bool finished = false;
    bool ready = false;

    BufferTransform transform = BufferTransform::Normal;
    std::optional<PresentationTime> presentationTime;
    QList<QRect> damageRects;
    std::optional<FailureReason> failureReason;

    void releaseFrameProxy(bool flushNow);
    void handleConnectionClosed();

    static void handleTransform(void* data, struct ext_image_copy_capture_frame_v1*, uint32_t rawTransform)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->finished) {
            return;
        }
        if (rawTransform > static_cast<uint32_t>(BufferTransform::Flipped270)) {
            qCWarning(lcExtImageCopyCapture) << "Ignoring invalid buffer transform:" << rawTransform;
            return;
        }
        self->transform = static_cast<BufferTransform>(rawTransform);
    }

    static void handleDamage(void* data, struct ext_image_copy_capture_frame_v1*, int32_t x, int32_t y, int32_t width,
                             int32_t height)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->finished) {
            return;
        }
        if (x < 0 || y < 0 || width <= 0 || height <= 0 || x > std::numeric_limits<int>::max() - width
            || y > std::numeric_limits<int>::max() - height) {
            qCWarning(lcExtImageCopyCapture) << "Ignoring malformed frame damage rect:" << x << y << width << height;
            return;
        }
        self->damageRects.append(QRect(x, y, width, height));
    }

    static void handlePresentationTime(void* data, struct ext_image_copy_capture_frame_v1*, uint32_t tvSecHi,
                                       uint32_t tvSecLo, uint32_t tvNsec)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->finished) {
            return;
        }
        if (tvNsec >= kMaxNanosecondsPerSecond) {
            qCWarning(lcExtImageCopyCapture) << "Ignoring invalid presentation_time tv_nsec:" << tvNsec;
            return;
        }
        const uint64_t seconds = (static_cast<uint64_t>(tvSecHi) << 32) | static_cast<uint64_t>(tvSecLo);
        self->presentationTime = PresentationTime{seconds, tvNsec};
    }

    static void handleReady(void* data, struct ext_image_copy_capture_frame_v1*)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->finished) {
            return;
        }
        self->finished = true;
        self->ready = true;
        // Destroy the Wayland frame proxy and clear the session's active slot
        // BEFORE emitting ready() so a slot can immediately create the next frame.
        self->releaseFrameProxy(true);

        QPointer<ExtImageCopyCaptureFrame> guard(self->owner);
        if (guard) {
            Q_EMIT guard->ready();
        }
    }

    static void handleFailed(void* data, struct ext_image_copy_capture_frame_v1*, uint32_t rawReason)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->finished) {
            return;
        }
        const FailureReason reason = mapFailureReason(rawReason);
        self->finished = true;
        self->ready = false;
        self->failureReason = reason;
        self->releaseFrameProxy(true);

        QPointer<ExtImageCopyCaptureFrame> guard(self->owner);
        if (guard) {
            Q_EMIT guard->failed(reason);
        }
    }

    static constexpr struct ext_image_copy_capture_frame_v1_listener s_frameListener = {
        .transform = &handleTransform,
        .damage = &handleDamage,
        .presentation_time = &handlePresentationTime,
        .ready = &handleReady,
        .failed = &handleFailed,
    };
};

// =====================================================================
// ExtImageCopyCaptureSession::Private
// =====================================================================

class ExtImageCopyCaptureSession::Private
{
public:
    struct Constraints
    {
        QSize bufferSize;
        QList<uint32_t> shmFormats;
        std::optional<dev_t> dmabufDevice;
        DmabufFormatMap dmabufFormats;
    };

    ExtImageCopyCaptureSession* owner = nullptr;
    std::shared_ptr<WaylandConnectionState> connection;
    WaylandConnectionState::CloseToken closeToken = 0;
    std::shared_ptr<ShmBinding> shmBinding;
    struct ext_image_copy_capture_session_v1* sessionProxy = nullptr;

    Constraints committed;
    Constraints pending;
    bool constraintsReady = false;
    bool stopped = false;

    QPointer<ExtImageCopyCaptureFrame> activeFrame;

    void destroySessionProxy(bool flushNow) noexcept
    {
        if (connection && closeToken != 0) {
            connection->removeCloseCallback(closeToken);
            closeToken = 0;
        }
        if (!sessionProxy) {
            return;
        }
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(sessionProxy), nullptr);
        if (!connection || !connection->closed) {
            ext_image_copy_capture_session_v1_destroy(sessionProxy);
            if (flushNow && connection) {
                connection->flush();
            }
        }
        sessionProxy = nullptr;
    }

    void handleConnectionClosed()
    {
        closeToken = 0;
        if (stopped) {
            return;
        }
        stopped = true;
        if (sessionProxy) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(sessionProxy), nullptr);
            sessionProxy = nullptr;
        }
        QPointer<ExtImageCopyCaptureSession> guard(owner);
        if (guard) {
            Q_EMIT guard->stoppedChanged();
        }
        if (guard) {
            Q_EMIT guard->stopped();
        }
    }

    static void handleBufferSize(void* data, struct ext_image_copy_capture_session_v1*, uint32_t width, uint32_t height)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            return;
        }
        if (width > static_cast<uint32_t>(std::numeric_limits<int>::max())
            || height > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
            qCWarning(lcExtImageCopyCapture) << "Ignoring overflowing buffer_size:" << width << "x" << height;
            return;
        }
        self->pending.bufferSize = QSize(static_cast<int>(width), static_cast<int>(height));
    }

    static void handleShmFormat(void* data, struct ext_image_copy_capture_session_v1*, uint32_t format)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            return;
        }
        if (!self->pending.shmFormats.contains(format)) {
            self->pending.shmFormats.append(format);
        }
    }

    static void handleDmabufDevice(void* data, struct ext_image_copy_capture_session_v1*, struct wl_array* device)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            return;
        }
        if (!device || device->size != sizeof(dev_t) || !device->data) {
            qCWarning(lcExtImageCopyCapture)
                << "Ignoring malformed dmabuf_device array of size" << (device ? device->size : 0);
            return;
        }
        dev_t dev{};
        std::memcpy(&dev, device->data, sizeof(dev_t));
        self->pending.dmabufDevice = dev;
    }

    static void handleDmabufFormat(void* data, struct ext_image_copy_capture_session_v1*, uint32_t format,
                                   struct wl_array* modifiers)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            return;
        }
        if (!modifiers || (modifiers->size % sizeof(uint64_t)) != 0 || (modifiers->size > 0 && !modifiers->data)) {
            qCWarning(lcExtImageCopyCapture)
                << "Ignoring malformed dmabuf_format modifier array of size" << (modifiers ? modifiers->size : 0);
            return;
        }
        auto& modList = self->pending.dmabufFormats[format];
        const std::size_t count = modifiers->size / sizeof(uint64_t);
        const auto* bytes = static_cast<const uint8_t*>(modifiers->data);
        for (std::size_t i = 0; i < count; ++i) {
            uint64_t mod = 0;
            std::memcpy(&mod, bytes + i * sizeof(uint64_t), sizeof(uint64_t));
            if (!modList.contains(mod)) {
                modList.append(mod);
            }
        }
    }

    static void handleDone(void* data, struct ext_image_copy_capture_session_v1*)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            return;
        }
        self->committed = std::exchange(self->pending, Constraints{});
        const bool becameReady = !self->constraintsReady;
        self->constraintsReady = true;

        QPointer<ExtImageCopyCaptureSession> guard(self->owner);
        if (becameReady && guard) {
            Q_EMIT guard->constraintsReadyChanged(true);
        }
        if (guard) {
            Q_EMIT guard->constraintsChanged();
        }
    }

    static void handleStopped(void* data, struct ext_image_copy_capture_session_v1*)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            return;
        }
        self->stopped = true;
        self->destroySessionProxy(true);

        QPointer<ExtImageCopyCaptureSession> guard(self->owner);
        if (guard) {
            Q_EMIT guard->stoppedChanged();
        }
        if (guard) {
            Q_EMIT guard->stopped();
        }
    }

    static constexpr struct ext_image_copy_capture_session_v1_listener s_sessionListener = {
        .buffer_size = &handleBufferSize,
        .shm_format = &handleShmFormat,
        .dmabuf_device = &handleDmabufDevice,
        .dmabuf_format = &handleDmabufFormat,
        .done = &handleDone,
        .stopped = &handleStopped,
    };
};

void ExtImageCopyCaptureFrame::Private::releaseFrameProxy(bool flushNow)
{
    if (connection && closeToken != 0) {
        connection->removeCloseCallback(closeToken);
        closeToken = 0;
    }
    if (session && session->d->activeFrame.data() == owner) {
        session->d->activeFrame.clear();
    }
    if (!frameProxy) {
        return;
    }
    wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(frameProxy), nullptr);
    if (!connection || !connection->closed) {
        ext_image_copy_capture_frame_v1_destroy(frameProxy);
        if (flushNow && connection) {
            connection->flush();
        }
    }
    frameProxy = nullptr;
}

void ExtImageCopyCaptureFrame::Private::handleConnectionClosed()
{
    closeToken = 0;
    if (finished) {
        return;
    }
    finished = true;
    ready = false;
    failureReason = FailureReason::Stopped;
    if (session && session->d->activeFrame.data() == owner) {
        session->d->activeFrame.clear();
    }
    if (frameProxy) {
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(frameProxy), nullptr);
        frameProxy = nullptr;
    }
    QPointer<ExtImageCopyCaptureFrame> guard(owner);
    if (guard) {
        Q_EMIT guard->failed(FailureReason::Stopped);
    }
}

// =====================================================================
// ExtImageCopyCaptureFrame
// =====================================================================

ExtImageCopyCaptureFrame::ExtImageCopyCaptureFrame(std::unique_ptr<Private> p)
    : QObject(nullptr)
    , d(std::move(p))
{
}

ExtImageCopyCaptureFrame::~ExtImageCopyCaptureFrame()
{
    d->releaseFrameProxy(true);
}

bool ExtImageCopyCaptureFrame::isCaptured() const
{
    return d->captured;
}

bool ExtImageCopyCaptureFrame::isFinished() const
{
    return d->finished;
}

bool ExtImageCopyCaptureFrame::isReady() const
{
    return d->ready;
}

ExtImageCopyCaptureFrame::BufferTransform ExtImageCopyCaptureFrame::transform() const
{
    return d->transform;
}

std::optional<ExtImageCopyCaptureFrame::PresentationTime> ExtImageCopyCaptureFrame::presentationTime() const
{
    return d->presentationTime;
}

QList<QRect> ExtImageCopyCaptureFrame::damageRects() const
{
    return d->damageRects;
}

std::optional<ExtImageCopyCaptureFrame::FailureReason> ExtImageCopyCaptureFrame::failureReason() const
{
    return d->failureReason;
}

bool ExtImageCopyCaptureFrame::attachBuffer(struct wl_buffer* buffer)
{
    if (!buffer || !d->frameProxy || d->captured || d->finished || (d->connection && d->connection->closed)) {
        return false;
    }
    ext_image_copy_capture_frame_v1_attach_buffer(d->frameProxy, buffer);
    d->hasBuffer = true;
    return true;
}

bool ExtImageCopyCaptureFrame::attachBuffer(const ShmBuffer& buffer)
{
    if (!buffer.isValid()) {
        return false;
    }
    if (auto bufConn = shmBufferConnection(buffer);
        bufConn && d->connection && (bufConn->closed || bufConn->display != d->connection->display)) {
        qCWarning(lcExtImageCopyCapture)
            << "attachBuffer() refused: ShmBuffer belongs to a closed or different Wayland display";
        return false;
    }
    return attachBuffer(buffer.rawBuffer());
}

bool ExtImageCopyCaptureFrame::damageBuffer(const QRect& rect)
{
    return damageBuffer(rect.x(), rect.y(), rect.width(), rect.height());
}

bool ExtImageCopyCaptureFrame::damageBuffer(int x, int y, int width, int height)
{
    if (!d->frameProxy || d->captured || d->finished || (d->connection && d->connection->closed)) {
        return false;
    }
    if (x < 0 || y < 0 || width <= 0 || height <= 0) {
        qCWarning(lcExtImageCopyCapture) << "Rejected invalid damageBuffer rect:" << x << y << width << height;
        return false;
    }
    ext_image_copy_capture_frame_v1_damage_buffer(d->frameProxy, x, y, width, height);
    return true;
}

bool ExtImageCopyCaptureFrame::capture()
{
    if (!d->frameProxy || d->captured || d->finished || !d->hasBuffer || (d->connection && d->connection->closed)) {
        return false;
    }
    d->captured = true;
    ext_image_copy_capture_frame_v1_capture(d->frameProxy);
    if (d->connection) {
        d->connection->flush();
    }
    return true;
}

// =====================================================================
// ExtImageCopyCaptureSession
// =====================================================================

ExtImageCopyCaptureSession::ExtImageCopyCaptureSession(std::unique_ptr<Private> p)
    : QObject(nullptr)
    , d(std::move(p))
{
}

ExtImageCopyCaptureSession::~ExtImageCopyCaptureSession()
{
    d->destroySessionProxy(true);
}

QSize ExtImageCopyCaptureSession::bufferSize() const
{
    return d->committed.bufferSize;
}

QList<uint32_t> ExtImageCopyCaptureSession::shmFormats() const
{
    return d->committed.shmFormats;
}

std::optional<dev_t> ExtImageCopyCaptureSession::dmabufDevice() const
{
    return d->committed.dmabufDevice;
}

ExtImageCopyCaptureSession::DmabufFormatMap ExtImageCopyCaptureSession::dmabufFormats() const
{
    return d->committed.dmabufFormats;
}

bool ExtImageCopyCaptureSession::isConstraintsReady() const
{
    return d->constraintsReady;
}

bool ExtImageCopyCaptureSession::isStopped() const
{
    return d->stopped || (d->connection && d->connection->closed);
}

bool ExtImageCopyCaptureSession::hasActiveFrame() const
{
    return !d->activeFrame.isNull();
}

std::unique_ptr<ExtImageCopyCaptureFrame> ExtImageCopyCaptureSession::createFrame()
{
    if (!d->sessionProxy || isStopped()) {
        return nullptr;
    }
    if (d->activeFrame) {
        qCWarning(lcExtImageCopyCapture)
            << "createFrame() refused: an active frame already exists for this capture session";
        return nullptr;
    }
    struct ext_image_copy_capture_frame_v1* rawFrame = ext_image_copy_capture_session_v1_create_frame(d->sessionProxy);
    if (!rawFrame) {
        qCWarning(lcExtImageCopyCapture) << "ext_image_copy_capture_session_v1_create_frame failed";
        return nullptr;
    }

    auto fp = std::make_unique<ExtImageCopyCaptureFrame::Private>();
    ExtImageCopyCaptureFrame::Private* rawFp = fp.get();
    std::unique_ptr<ExtImageCopyCaptureFrame> frame(new ExtImageCopyCaptureFrame(std::move(fp)));
    rawFp->owner = frame.get();
    rawFp->session = this;
    rawFp->connection = d->connection;
    rawFp->frameProxy = rawFrame;

    ext_image_copy_capture_frame_v1_add_listener(rawFrame, &ExtImageCopyCaptureFrame::Private::s_frameListener, rawFp);
    if (rawFp->connection) {
        rawFp->closeToken =
            rawFp->connection->addCloseCallback([frameGuard = QPointer<ExtImageCopyCaptureFrame>(frame.get())] {
                if (frameGuard) {
                    frameGuard->d->handleConnectionClosed();
                }
            });
    }
    d->activeFrame = frame.get();
    if (d->connection) {
        d->connection->flush();
    }
    return frame;
}

ShmBuffer ExtImageCopyCaptureSession::createShmBuffer() const
{
    if (!d->constraintsReady || d->committed.bufferSize.isEmpty()) {
        return {};
    }
    const std::optional<uint32_t> chosen = ShmBuffer::choosePreferredShmFormat(d->committed.shmFormats);
    if (!chosen.has_value()) {
        return {};
    }
    return createShmBuffer(*chosen);
}

ShmBuffer ExtImageCopyCaptureSession::createShmBuffer(uint32_t wlShmFormat) const
{
    if (!d->constraintsReady || d->committed.bufferSize.isEmpty() || !d->shmBinding || !d->shmBinding->shm) {
        return {};
    }
    return createTrackedShmBuffer(d->shmBinding->shm, d->committed.bufferSize, wlShmFormat, d->connection);
}

// =====================================================================
// ExtImageCopyCaptureManager::Private
// =====================================================================

class ExtImageCopyCaptureManager::Private
{
public:
    ExtImageCopyCaptureManager* owner = nullptr;
    QPointer<QtWaylandClient::QWaylandDisplay> qtDisplay;
    std::shared_ptr<WaylandConnectionState> connection;
    std::shared_ptr<ShmBinding> shmBinding;
    struct wl_registry* registry = nullptr;
    bool ownsRegistry = false;

    std::vector<AdvertisedGlobal> advertisedCapture;
    struct ext_image_copy_capture_manager_v1* captureManager = nullptr;
    uint32_t captureManagerName = 0;

    std::vector<AdvertisedGlobal> advertisedShm;

    bool reportedAvailable = false;
    bool suppressSignals = false;

    void reportAvailability()
    {
        const bool now = (captureManager != nullptr);
        if (now == reportedAvailable) {
            return;
        }
        reportedAvailable = now;
        if (suppressSignals) {
            return;
        }
        QPointer<ExtImageCopyCaptureManager> guard(owner);
        if (guard) {
            Q_EMIT guard->availableChanged(now);
        }
    }

    void bindAdvertisedCapture()
    {
        if (captureManager || !registry || advertisedCapture.empty() || (connection && connection->closed)) {
            return;
        }
        const AdvertisedGlobal global = advertisedCapture.front();
        const uint32_t bindVersion = std::min(global.version, kMaxCaptureManagerVersion);
        captureManager = static_cast<struct ext_image_copy_capture_manager_v1*>(
            wl_registry_bind(registry, global.name, &ext_image_copy_capture_manager_v1_interface, bindVersion));
        if (!captureManager) {
            qCWarning(lcExtImageCopyCapture) << "Failed to bind ext_image_copy_capture_manager_v1";
            return;
        }
        captureManagerName = global.name;
        qCDebug(lcExtImageCopyCapture).nospace() << "Bound ext_image_copy_capture_manager_v1 v" << bindVersion;
    }

    void bindAdvertisedShm()
    {
        if ((shmBinding && shmBinding->shm) || !registry || advertisedShm.empty()
            || (connection && connection->closed)) {
            return;
        }
        const AdvertisedGlobal global = advertisedShm.front();
        const uint32_t bindVersion = std::min(global.version, kMaxShmVersion);
        auto* rawShm =
            static_cast<struct wl_shm*>(wl_registry_bind(registry, global.name, &wl_shm_interface, bindVersion));
        if (!rawShm) {
            qCWarning(lcExtImageCopyCapture) << "Failed to bind wl_shm";
            return;
        }
        if (!shmBinding) {
            shmBinding = std::make_shared<ShmBinding>();
        }
        shmBinding->connection = connection;
        shmBinding->shm = rawShm;
        shmBinding->globalName = global.name;
        shmBinding->boundVersion = bindVersion;
    }

    void bindGlobal(struct wl_registry* reg, uint32_t name, const char* interface, uint32_t version)
    {
        if (!reg || !interface || version == 0) {
            return;
        }
        if (std::strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
            const auto existing =
                std::find_if(advertisedCapture.begin(), advertisedCapture.end(), [name](const AdvertisedGlobal& g) {
                    return g.name == name;
                });
            if (existing == advertisedCapture.end()) {
                advertisedCapture.push_back(AdvertisedGlobal{name, version});
            }
            if (!ownsRegistry) {
                registry = reg;
            }
            if (captureManager) {
                return;
            }
            bindAdvertisedCapture();
            if (captureManager && connection) {
                connection->flush();
            }
            reportAvailability();
            return;
        }

        if (std::strcmp(interface, wl_shm_interface.name) == 0) {
            const auto existing =
                std::find_if(advertisedShm.begin(), advertisedShm.end(), [name](const AdvertisedGlobal& g) {
                    return g.name == name;
                });
            if (existing == advertisedShm.end()) {
                advertisedShm.push_back(AdvertisedGlobal{name, version});
            }
            if (!ownsRegistry) {
                registry = reg;
            }
            if (shmBinding && shmBinding->shm) {
                return;
            }
            bindAdvertisedShm();
            if (shmBinding && shmBinding->shm && connection) {
                connection->flush();
            }
        }
    }

    void handleGlobalRemoval(uint32_t name)
    {
        std::erase_if(advertisedCapture, [name](const AdvertisedGlobal& g) {
            return g.name == name;
        });
        std::erase_if(advertisedShm, [name](const AdvertisedGlobal& g) {
            return g.name == name;
        });

        const bool sendDestroy = !connection || !connection->closed;
        if (captureManager && name == captureManagerName) {
            qCDebug(lcExtImageCopyCapture) << "ext_image_copy_capture_manager_v1 global removed";
            if (sendDestroy) {
                ext_image_copy_capture_manager_v1_destroy(captureManager);
            }
            captureManager = nullptr;
            captureManagerName = 0;
            bindAdvertisedCapture();
            if (sendDestroy && connection) {
                connection->flush();
            }
            reportAvailability();
            return;
        }
        if (shmBinding && shmBinding->shm && name == shmBinding->globalName) {
            shmBinding->destroy();
            bindAdvertisedShm();
            if (sendDestroy && connection) {
                connection->flush();
            }
        }
    }

    void abandonConnection(bool notify)
    {
        auto oldConn = connection;
        QPointer<ExtImageCopyCaptureManager> guard(owner);

        // Clear all proxies and manager state before notifying child callbacks.
        captureManager = nullptr;
        captureManagerName = 0;
        advertisedCapture.clear();
        advertisedShm.clear();
        if (shmBinding) {
            shmBinding->shm = nullptr;
            shmBinding->globalName = 0;
            shmBinding->boundVersion = 0;
            shmBinding.reset();
        }
        if (registry && ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
        }
        registry = nullptr;
        ownsRegistry = false;

        if (oldConn) {
            oldConn->markClosed();
        }
        if (notify && guard) {
            guard->d->reportAvailability();
        }
    }

    void teardown()
    {
        const bool sendDestroy = connection && !connection->closed;
        if (captureManager) {
            if (sendDestroy) {
                ext_image_copy_capture_manager_v1_destroy(captureManager);
            }
            captureManager = nullptr;
            captureManagerName = 0;
        }
        advertisedCapture.clear();
        advertisedShm.clear();
        // Release our reference to shmBinding: if no session holds it, its
        // destructor releases wl_shm. Sessions that outlive the manager keep
        // their own shared_ptr to shmBinding so createShmBuffer() remains valid.
        shmBinding.reset();
        if (registry && ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
            if (sendDestroy) {
                wl_registry_destroy(registry);
            }
        }
        registry = nullptr;
        ownsRegistry = false;
        if (sendDestroy && connection) {
            connection->flush();
        }
    }

    static void handleGlobal(void* data, struct wl_registry* reg, uint32_t name, const char* interface,
                             uint32_t version)
    {
        if (!data) {
            return;
        }
        static_cast<Private*>(data)->bindGlobal(reg, name, interface, version);
    }

    static void handleGlobalRemove(void* data, struct wl_registry*, uint32_t name)
    {
        if (!data) {
            return;
        }
        static_cast<Private*>(data)->handleGlobalRemoval(name);
    }

    static constexpr struct wl_registry_listener s_registryListener = {
        .global = &handleGlobal,
        .global_remove = &handleGlobalRemove,
    };
};

// =====================================================================
// ExtImageCopyCaptureManager
// =====================================================================

ExtImageCopyCaptureManager::ExtImageCopyCaptureManager(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;

    QtWaylandClient::QWaylandDisplay* qtDisplay = qtWaylandDisplay();
    if (qtDisplay) {
        const bool onGuiThread = QThread::currentThread() == qtDisplay->thread();
        Q_ASSERT_X(onGuiThread, "ExtImageCopyCaptureManager", "construct on the GUI thread");
        if (!onGuiThread) {
            qCWarning(lcExtImageCopyCapture) << "ExtImageCopyCaptureManager constructed off the GUI thread stays inert";
            qtDisplay = nullptr;
        }
    }
    if (!qtDisplay) {
        qCDebug(lcExtImageCopyCapture) << "No Wayland display. ExtImageCopyCaptureManager stays inert";
        return;
    }

    d->qtDisplay = qtDisplay;
    d->connection = std::make_shared<WaylandConnectionState>();
    d->connection->display = qtDisplay->wl_display();
    d->shmBinding = std::make_shared<ShmBinding>();
    d->shmBinding->connection = d->connection;

    const auto onGlobalAdded = [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
        if (!d->qtDisplay) {
            return;
        }
        struct wl_display* currentDisplay = d->qtDisplay->wl_display();
        if (!currentDisplay) {
            return;
        }
        if (d->connection && (d->connection->closed || d->connection->display != currentDisplay)) {
            QPointer<ExtImageCopyCaptureManager> self(this);
            d->abandonConnection(true);
            if (!self || !d->qtDisplay) {
                return;
            }
            d->connection = std::make_shared<WaylandConnectionState>();
            d->connection->display = currentDisplay;
            d->shmBinding = std::make_shared<ShmBinding>();
            d->shmBinding->connection = d->connection;
            trackQtDisplayClose(d->qtDisplay.data(), d->connection);
        }
        d->bindGlobal(global.registry, global.id, global.interface.toLatin1().constData(), global.version);
    };

    d->suppressSignals = true;
    const auto globals = qtDisplay->globals();
    for (const auto& global : globals) {
        onGlobalAdded(global);
    }
    d->suppressSignals = false;

    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalAdded, this, onGlobalAdded);
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalRemoved, this,
            [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
                if (d->connection
                    && (d->connection->closed
                        || (d->connection->display && wl_display_get_error(d->connection->display) != 0))) {
                    d->abandonConnection(true);
                    return;
                }
                d->handleGlobalRemoval(global.id);
            });
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::connected, this, [this] {
        if (d->qtDisplay && d->connection
            && (d->connection->closed || d->connection->display != d->qtDisplay->wl_display())) {
            d->abandonConnection(true);
        }
    });
    connect(qtDisplay, &QObject::destroyed, this, [this] {
        d->qtDisplay = nullptr;
        d->abandonConnection(true);
    });
    trackQtDisplayClose(qtDisplay, d->connection);
}

ExtImageCopyCaptureManager::ExtImageCopyCaptureManager(struct wl_display* display, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    if (!display) {
        qCDebug(lcExtImageCopyCapture) << "No Wayland display. ExtImageCopyCaptureManager stays inert";
        return;
    }

    d->connection = std::make_shared<WaylandConnectionState>();
    d->connection->display = display;
    d->shmBinding = std::make_shared<ShmBinding>();
    d->shmBinding->connection = d->connection;
    d->registry = wl_display_get_registry(display);
    if (!d->registry) {
        qCWarning(lcExtImageCopyCapture) << "Failed to acquire wl_registry for ExtImageCopyCaptureManager";
        d->connection->display = nullptr;
        return;
    }
    d->ownsRegistry = true;
    wl_registry_add_listener(d->registry, &Private::s_registryListener, d.get());
    d->connection->flush();
}

ExtImageCopyCaptureManager::~ExtImageCopyCaptureManager()
{
    d->teardown();
}

bool ExtImageCopyCaptureManager::isAvailable() const
{
    return d->captureManager != nullptr;
}

bool ExtImageCopyCaptureManager::hasShm() const
{
    return d->shmBinding && d->shmBinding->shm != nullptr;
}

struct wl_shm* ExtImageCopyCaptureManager::shm() const
{
    return d->shmBinding ? d->shmBinding->shm : nullptr;
}

ShmBuffer ExtImageCopyCaptureManager::createShmBuffer(const QSize& size, uint32_t wlShmFormat) const
{
    if (!d->shmBinding || !d->shmBinding->shm) {
        return {};
    }
    return createTrackedShmBuffer(d->shmBinding->shm, size, wlShmFormat, d->connection);
}

std::unique_ptr<ExtImageCopyCaptureSession>
ExtImageCopyCaptureManager::createSession(const ExtImageCaptureSource& source, Options options)
{
    if (!source.isValid()) {
        return nullptr;
    }
    if (auto sourceConn = extImageCaptureSourceConnection(source);
        sourceConn && d->connection && (sourceConn->closed || sourceConn->display != d->connection->display)) {
        qCWarning(lcExtImageCopyCapture)
            << "createSession() refused: capture source belongs to a closed or different Wayland display";
        return nullptr;
    }
    return createSession(source.rawHandle(), options);
}

std::unique_ptr<ExtImageCopyCaptureSession>
ExtImageCopyCaptureManager::createSession(struct ext_image_capture_source_v1* source, Options options)
{
    if (!d->captureManager || !source || (d->connection && d->connection->closed)) {
        return nullptr;
    }
    uint32_t wireOptions = 0;
    if (options.testFlag(Option::PaintCursors)) {
        wireOptions |= EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS;
    }
    struct ext_image_copy_capture_session_v1* rawSession =
        ext_image_copy_capture_manager_v1_create_session(d->captureManager, source, wireOptions);
    if (!rawSession) {
        qCWarning(lcExtImageCopyCapture) << "ext_image_copy_capture_manager_v1_create_session failed";
        return nullptr;
    }

    auto sp = std::make_unique<ExtImageCopyCaptureSession::Private>();
    ExtImageCopyCaptureSession::Private* rawSp = sp.get();
    std::unique_ptr<ExtImageCopyCaptureSession> session(new ExtImageCopyCaptureSession(std::move(sp)));
    rawSp->owner = session.get();
    rawSp->connection = d->connection;
    rawSp->shmBinding = d->shmBinding;
    rawSp->sessionProxy = rawSession;

    ext_image_copy_capture_session_v1_add_listener(rawSession, &ExtImageCopyCaptureSession::Private::s_sessionListener,
                                                   rawSp);
    if (rawSp->connection) {
        rawSp->closeToken =
            rawSp->connection->addCloseCallback([sessionGuard = QPointer<ExtImageCopyCaptureSession>(session.get())] {
                if (sessionGuard) {
                    sessionGuard->d->handleConnectionClosed();
                }
            });
    }
    if (d->connection) {
        d->connection->flush();
    }
    return session;
}

void abandonCaptureManagerConnection(ExtImageCopyCaptureManager& manager, bool notify)
{
    manager.d->abandonConnection(notify);
}

} // namespace PhosphorWayland
