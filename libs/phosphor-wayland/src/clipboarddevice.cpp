// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/ClipboardDevice.h>

#include "clipboardpipereader.h"
#include "qpa/data_control_protocol.h"
#include "qpa/layershellintegration.h"

#include <QHash>
#include <QLoggingCategory>
#include <QPointer>
#include <QSocketNotifier>

// Private Qt Wayland: no public API gives Qt's QWaylandDisplay (its seats, its request flush).
#include <QtWaylandClient/private/qwaylanddisplay_p.h>
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>

#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <expected>
#include <optional>
#include <vector>

Q_LOGGING_CATEGORY(lcClipboardDevice, "phosphorwayland.clipboarddevice")

namespace PhosphorWayland {

namespace {
// Upper bound on a single clipboard payload we buffer in memory. Clipboard
// content is untrusted external input: any application can own the selection, so
// without a ceiling a hostile or runaway producer could stream unbounded bytes
// down the pipe and exhaust memory. A selection larger than this is dropped and
// delivered as a failed (empty) read rather than truncated, so a partial image
// or document is never recorded.
constexpr qint64 kMaxReadBytes = 100 * 1024 * 1024; // 100 MiB

// A read that the reader thread has, and that waits for its answer.
struct PendingRead
{
    quint64 id = 0;
    QString mimeType;
    qint64 maxBytes = 0;
    bool hasId = false; // of read(), else of receive()
};

// One in-flight asynchronous write servicing a paste request.
struct WriteContext
{
    QString mimeType;
    QByteArray data;
    qint64 offset = 0;
    int fd = -1;
    QSocketNotifier* notifier = nullptr;
};

// Blocks SIGPIPE in this thread around a write to a pipe, and takes back a
// SIGPIPE that the write raised, so that a reader that went away is an EPIPE and
// not the end of the program. What the whole process does with the signal stays.
//
// A copy of phosphor-channel's SigpipeBlock (libs/phosphor-channel/src/Stream.cpp),
// as in phosphor-mcp. The libraries do not depend on each other. Keep them in step.
class SigpipeBlock
{
public:
    SigpipeBlock()
    {
        sigemptyset(&m_pipe);
        sigaddset(&m_pipe, SIGPIPE);
        m_wasPending = isPending();
        m_blocked = pthread_sigmask(SIG_BLOCK, &m_pipe, &m_old) == 0;
    }
    ~SigpipeBlock()
    {
        if (!m_blocked)
            return;
        if (!m_wasPending && isPending()) {
            const timespec now{};
            while (sigtimedwait(&m_pipe, nullptr, &now) < 0 && errno == EINTR) { }
        }
        pthread_sigmask(SIG_SETMASK, &m_old, nullptr);
    }
    Q_DISABLE_COPY_MOVE(SigpipeBlock)

private:
    static bool isPending()
    {
        sigset_t pending;
        sigpending(&pending);
        return sigismember(&pending, SIGPIPE) == 1;
    }

    sigset_t m_pipe;
    sigset_t m_old;
    bool m_wasPending = false;
    bool m_blocked = false;
};

// Release a context's notifier + fd. Closing the fd before deleteLater ensures
// the (disabled) notifier can never fire on a closed/reused descriptor.
void finalizeIo(int& fd, QSocketNotifier*& notifier)
{
    if (notifier) {
        notifier->setEnabled(false);
        notifier->deleteLater();
        notifier = nullptr;
    }
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}
} // namespace

// The device speaks one of two protocols with the same requests and events:
// ext-data-control-v1, the standard one, and wlr-data-control-unstable-v1, the
// older one that upstream deprecates in favor of it. The device logic is written
// once, on untyped proxies, and calls the requests through a DataControlOps
// table that Private::Protocol<P> fills for each protocol.
struct DataControlOps
{
    const char* name;
    // The bound manager, or nullptr when the compositor does not advertise it.
    struct wl_proxy* (*manager)(LayerShellIntegration* integration);
    // Each of these that makes an object also attaches its listener with data.
    struct wl_proxy* (*getDevice)(struct wl_proxy* manager, struct wl_seat* seat, void* data);
    void (*setSelection)(struct wl_proxy* device, struct wl_proxy* source);
    void (*destroyDevice)(struct wl_proxy* device);
    void (*listenOffer)(struct wl_proxy* offer, void* data);
    void (*receive)(struct wl_proxy* offer, const char* mimeType, int32_t fd);
    void (*destroyOffer)(struct wl_proxy* offer);
    struct wl_proxy* (*createSource)(struct wl_proxy* manager, void* data);
    void (*offerMime)(struct wl_proxy* source, const char* mimeType);
    void (*destroySource)(struct wl_proxy* source);
};

// The C types and functions of one protocol, named from its prefix, and the
// LayerShellIntegration accessor of its manager.
#define PHOSPHOR_DATA_CONTROL_TRAITS(Name, prefix, accessor)                                                           \
    struct Name                                                                                                        \
    {                                                                                                                  \
        using Manager = struct prefix##_manager_v1;                                                                    \
        using Device = struct prefix##_device_v1;                                                                      \
        using Offer = struct prefix##_offer_v1;                                                                        \
        using Source = struct prefix##_source_v1;                                                                      \
        using DeviceListener = struct prefix##_device_v1_listener;                                                     \
        using OfferListener = struct prefix##_offer_v1_listener;                                                       \
        using SourceListener = struct prefix##_source_v1_listener;                                                     \
        static Manager* manager(LayerShellIntegration* integration)                                                    \
        {                                                                                                              \
            return integration->accessor();                                                                            \
        }                                                                                                              \
        static Device* getDevice(Manager* m, struct wl_seat* seat)                                                     \
        {                                                                                                              \
            return prefix##_manager_v1_get_data_device(m, seat);                                                       \
        }                                                                                                              \
        static Source* createSource(Manager* m)                                                                        \
        {                                                                                                              \
            return prefix##_manager_v1_create_data_source(m);                                                          \
        }                                                                                                              \
        static void addListener(Device* d, const DeviceListener* l, void* data)                                        \
        {                                                                                                              \
            prefix##_device_v1_add_listener(d, l, data);                                                               \
        }                                                                                                              \
        static void addListener(Offer* o, const OfferListener* l, void* data)                                          \
        {                                                                                                              \
            prefix##_offer_v1_add_listener(o, l, data);                                                                \
        }                                                                                                              \
        static void addListener(Source* s, const SourceListener* l, void* data)                                        \
        {                                                                                                              \
            prefix##_source_v1_add_listener(s, l, data);                                                               \
        }                                                                                                              \
        static void setSelection(Device* d, Source* s)                                                                 \
        {                                                                                                              \
            prefix##_device_v1_set_selection(d, s);                                                                    \
        }                                                                                                              \
        static void receive(Offer* o, const char* mimeType, int32_t fd)                                                \
        {                                                                                                              \
            prefix##_offer_v1_receive(o, mimeType, fd);                                                                \
        }                                                                                                              \
        static void offerMime(Source* s, const char* mimeType)                                                         \
        {                                                                                                              \
            prefix##_source_v1_offer(s, mimeType);                                                                     \
        }                                                                                                              \
        static void destroy(Device* d)                                                                                 \
        {                                                                                                              \
            prefix##_device_v1_destroy(d);                                                                             \
        }                                                                                                              \
        static void destroy(Offer* o)                                                                                  \
        {                                                                                                              \
            prefix##_offer_v1_destroy(o);                                                                              \
        }                                                                                                              \
        static void destroy(Source* s)                                                                                 \
        {                                                                                                              \
            prefix##_source_v1_destroy(s);                                                                             \
        }                                                                                                              \
    };

PHOSPHOR_DATA_CONTROL_TRAITS(ExtDataControl, ext_data_control, extDataControlManager)
PHOSPHOR_DATA_CONTROL_TRAITS(WlrDataControl, zwlr_data_control, wlrDataControlManager)
#undef PHOSPHOR_DATA_CONTROL_TRAITS

class ClipboardDevice::Private
{
public:
    ClipboardDevice* owner = nullptr;

    // The requests of the protocol the device was made with, chosen once in
    // ensureDevice(): ext-data-control when the compositor has it, else wlr.
    const DataControlOps* ops = nullptr;

    struct wl_proxy* device = nullptr;

    // The offer that is the current clipboard selection, plus its MIME types.
    struct wl_proxy* currentOffer = nullptr;
    QStringList currentMimes;

    // Offers introduced by `data_offer` but not yet promoted by `selection`;
    // their `offer` events accumulate the MIME types here.
    QHash<struct wl_proxy*, QStringList> pendingOffers;

    // Selection we own (set via setSelection), and the bytes we serve per type.
    struct wl_proxy* source = nullptr;
    QMap<QString, QByteArray> sourceData;

    // Reads the pipes in its own thread, from the first read on.
    std::unique_ptr<ClipboardPipeReader> reader;
    QSocketNotifier* resultNotifier = nullptr;
    std::vector<PendingRead> reads;
    // The reads that ended with the seat and still wait for their signal.
    std::vector<PendingRead> endedReads;
    quint64 lastReadId = 0;
    std::vector<std::unique_ptr<WriteContext>> writes;

    // The protocol whose manager the compositor advertises, ext first, or
    // nullptr when it advertises neither.
    static const DataControlOps* availableOps();

    void ensureDevice();
    void teardownDevice();
    void destroyOffer(struct wl_proxy* offer);
    void clearPendingOffers(struct wl_proxy* except);
    void destroySource();
    void flush();
    void sendRequests();

    bool ensureReader();
    std::expected<quint64, QString> startRead(const QString& mimeType, qint64 maxBytes, bool hasId);
    void takeResult();
    static void report(ClipboardDevice* device, const PendingRead& read, bool ok, const QByteArray& data);
    void startWrite(const QByteArray& data, int writeFd);
    void finishWrite(WriteContext* ctx);

    // ─── events, the same for both protocols ───────────────────────────
    static void handleDataOffer(void* data, struct wl_proxy* offer);
    static void handleSelection(void* data, struct wl_proxy* offer);
    static void handleFinished(void* data);
    static void handleOfferMime(void* data, struct wl_proxy* offer, const char* mimeType);
    static void handleSend(void* data, const char* mimeType, int32_t fd);
    static void handleCancelled(void* data);

    // The listeners and the DataControlOps of one protocol (ExtDataControl or
    // WlrDataControl). Nested, so that it can reach the handlers above.
    template<typename P>
    struct Protocol;
};

template<typename P>
struct ClipboardDevice::Private::Protocol
{
    static struct wl_proxy* proxy(void* object)
    {
        return static_cast<struct wl_proxy*>(object);
    }

    // The listeners, which turn each typed event into the shared handler.
    static void dataOffer(void* data, typename P::Device*, typename P::Offer* offer)
    {
        handleDataOffer(data, proxy(offer));
    }
    static void selection(void* data, typename P::Device*, typename P::Offer* offer)
    {
        handleSelection(data, proxy(offer));
    }
    static void finished(void* data, typename P::Device*)
    {
        handleFinished(data);
    }
    static void primarySelection(void* data, typename P::Device*, typename P::Offer* offer)
    {
        // Nobody reads the primary selection here. Its offer is ours to destroy, or
        // one would stay for each text that the user marks.
        auto* self = static_cast<Private*>(data);
        if (self && offer && self->pendingOffers.remove(proxy(offer)))
            self->destroyOffer(proxy(offer));
    }
    static void offerMime(void* data, typename P::Offer* offer, const char* mimeType)
    {
        handleOfferMime(data, proxy(offer), mimeType);
    }
    static void send(void* data, typename P::Source*, const char* mimeType, int32_t fd)
    {
        handleSend(data, mimeType, fd);
    }
    static void cancelled(void* data, typename P::Source*)
    {
        handleCancelled(data);
    }

    static constexpr typename P::DeviceListener deviceListener = {
        .data_offer = dataOffer,
        .selection = selection,
        .finished = finished,
        .primary_selection = primarySelection,
    };
    static constexpr typename P::OfferListener offerListener = {
        .offer = offerMime,
    };
    static constexpr typename P::SourceListener sourceListener = {
        .send = send,
        .cancelled = cancelled,
    };

    static const DataControlOps& ops(const char* name)
    {
        static const DataControlOps table = {
            .name = name,
            .manager =
                [](LayerShellIntegration* integration) {
                    return proxy(P::manager(integration));
                },
            .getDevice =
                [](struct wl_proxy* m, struct wl_seat* seat, void* data) {
                    auto* d = P::getDevice(reinterpret_cast<typename P::Manager*>(m), seat);
                    if (d)
                        P::addListener(d, &deviceListener, data);
                    return proxy(d);
                },
            .setSelection =
                [](struct wl_proxy* d, struct wl_proxy* s) {
                    P::setSelection(reinterpret_cast<typename P::Device*>(d), reinterpret_cast<typename P::Source*>(s));
                },
            .destroyDevice =
                [](struct wl_proxy* d) {
                    P::destroy(reinterpret_cast<typename P::Device*>(d));
                },
            .listenOffer =
                [](struct wl_proxy* o, void* data) {
                    P::addListener(reinterpret_cast<typename P::Offer*>(o), &offerListener, data);
                },
            .receive =
                [](struct wl_proxy* o, const char* mimeType, int32_t fd) {
                    P::receive(reinterpret_cast<typename P::Offer*>(o), mimeType, fd);
                },
            .destroyOffer =
                [](struct wl_proxy* o) {
                    P::destroy(reinterpret_cast<typename P::Offer*>(o));
                },
            .createSource =
                [](struct wl_proxy* m, void* data) {
                    auto* s = P::createSource(reinterpret_cast<typename P::Manager*>(m));
                    if (s)
                        P::addListener(s, &sourceListener, data);
                    return proxy(s);
                },
            .offerMime =
                [](struct wl_proxy* s, const char* mimeType) {
                    P::offerMime(reinterpret_cast<typename P::Source*>(s), mimeType);
                },
            .destroySource =
                [](struct wl_proxy* s) {
                    P::destroy(reinterpret_cast<typename P::Source*>(s));
                },
        };
        return table;
    }
};

const DataControlOps* ClipboardDevice::Private::availableOps()
{
    auto* integration = LayerShellIntegration::instance();
    if (!integration)
        return nullptr;
    if (integration->extDataControlManager())
        return &Protocol<ExtDataControl>::ops("ext-data-control-v1");
    if (integration->wlrDataControlManager())
        return &Protocol<WlrDataControl>::ops("wlr-data-control-unstable-v1");
    return nullptr;
}

void ClipboardDevice::Private::flush()
{
    auto* integration = LayerShellIntegration::instance();
    if (integration && integration->display())
        integration->display()->flushRequests();
}

/// Not flush(), which also dispatches events: a caller of this one runs no slot.
void ClipboardDevice::Private::sendRequests()
{
    auto* integration = LayerShellIntegration::instance();
    if (integration && integration->display())
        wl_display_flush(integration->display()->wl_display());
}

void ClipboardDevice::Private::ensureDevice()
{
    if (device)
        return;
    auto* integration = LayerShellIntegration::instance();
    if (!integration)
        return;
    const DataControlOps* chosen = availableOps();
    if (!chosen)
        return;
    struct wl_proxy* manager = chosen->manager(integration);
    auto* display = integration->display();
    if (!display)
        return;
    const auto seats = display->inputDevices();
    if (seats.isEmpty()) {
        qCWarning(lcClipboardDevice) << "No input seat available for the clipboard device";
        return;
    }
    struct wl_seat* seat = seats.first()->wl_seat();
    if (!seat)
        return;
    device = chosen->getDevice(manager, seat, this);
    if (device) {
        ops = chosen;
        qCDebug(lcClipboardDevice) << "clipboard device on" << ops->name;
    }
}

void ClipboardDevice::Private::destroyOffer(struct wl_proxy* offer)
{
    if (offer) {
        // Sever the listener's back-pointer before destroying, so any event still
        // queued for this offer dispatches with data == nullptr and is dropped.
        wl_proxy_set_user_data(offer, nullptr);
        ops->destroyOffer(offer);
    }
}

void ClipboardDevice::Private::clearPendingOffers(struct wl_proxy* except)
{
    for (auto it = pendingOffers.begin(); it != pendingOffers.end();) {
        struct wl_proxy* offer = it.key();
        if (offer == except) {
            ++it;
            continue;
        }
        destroyOffer(offer);
        it = pendingOffers.erase(it);
    }
}

void ClipboardDevice::Private::destroySource()
{
    if (source) {
        wl_proxy_set_user_data(source, nullptr);
        ops->destroySource(source);
        source = nullptr;
    }
    sourceData.clear();
}

void ClipboardDevice::Private::teardownDevice()
{
    // The end of the reader closes the pipes of all reads. No result comes after it.
    if (resultNotifier) {
        resultNotifier->setEnabled(false);
        resultNotifier->deleteLater();
        resultNotifier = nullptr;
    }
    reader.reset();
    reads.clear();
    // Not finishWrite() here: it takes the context out of the vector of this loop.
    for (auto& ctx : writes)
        finalizeIo(ctx->fd, ctx->notifier);
    writes.clear();

    destroySource();
    clearPendingOffers(nullptr);
    destroyOffer(currentOffer);
    currentOffer = nullptr;
    currentMimes.clear();

    if (device) {
        wl_proxy_set_user_data(device, nullptr);
        ops->destroyDevice(device);
        device = nullptr;
    }
    ops = nullptr;
}

// ─── reads ──────────────────────────────────────────────────────────────

bool ClipboardDevice::Private::ensureReader()
{
    if (reader)
        return true;
    reader = ClipboardPipeReader::create();
    if (!reader)
        return false;
    resultNotifier = new QSocketNotifier(reader->resultFd(), QSocketNotifier::Read, owner);
    QObject::connect(resultNotifier, &QSocketNotifier::activated, owner, [this] {
        takeResult();
    });
    return true;
}

/// Asks for the current selection as @p mimeType. The caller must send the request.
std::expected<quint64, QString> ClipboardDevice::Private::startRead(const QString& mimeType, qint64 maxBytes,
                                                                    bool hasId)
{
    if (!currentOffer || !currentMimes.contains(mimeType))
        return std::unexpected(QStringLiteral("The clipboard has no %1.").arg(mimeType));
    if (!ensureReader()) {
        const QString reason = QString::fromLocal8Bit(strerror(errno));
        qCWarning(lcClipboardDevice).noquote() << "the read of" << mimeType << "failed, no thread for it:" << reason;
        return std::unexpected(QStringLiteral("The system gives no thread for the read: %1.").arg(reason));
    }
    int fds[2] = {-1, -1};
    // Only our end does not block. The other program gets the write end, and one that
    // does not expect a full pipe would stop there, so its content would come cut.
    int copy = -1;
    if (::pipe2(fds, O_CLOEXEC) != 0 || ::fcntl(fds[0], F_SETFL, O_NONBLOCK) == -1
        || (copy = ::fcntl(fds[1], F_DUPFD_CLOEXEC, 0)) == -1) {
        const QString reason = QString::fromLocal8Bit(strerror(errno));
        qCWarning(lcClipboardDevice).noquote() << "the read of" << mimeType << "failed, no pipe for it:" << reason;
        for (const int fd : fds) {
            if (fd >= 0)
                ::close(fd);
        }
        return std::unexpected(QStringLiteral("The system gives no pipe for the read: %1.").arg(reason));
    }
    // The library of Wayland makes such a copy for the request. When the system has no
    // file for it, the connection ends, and Qt ends the program. So this one keeps the
    // place until the request.
    ::close(copy);
    ops->receive(currentOffer, mimeType.toUtf8().constData(), fds[1]);
    ::close(fds[1]); // the compositor keeps its dup of the write end
    const quint64 id = ++lastReadId;
    reads.push_back({id, mimeType, maxBytes, hasId});
    reader->add(id, fds[0], maxBytes);
    return id;
}

void ClipboardDevice::Private::takeResult()
{
    const std::optional<ClipboardPipeReader::Result> result = reader->takeResult();
    if (!result)
        return;
    // Not std::ranges::find, which would be one more exported symbol of this library.
    const auto found = std::find_if(reads.begin(), reads.end(), [&result](const PendingRead& pending) {
        return pending.id == result->id;
    });
    // A canceled read can still have a result.
    if (found == reads.end())
        return;
    const PendingRead read = *found;
    reads.erase(found);
    if (result->end == ClipboardPipeReader::End::TooLarge) {
        qCWarning(lcClipboardDevice) << "clipboard payload for" << read.mimeType << "exceeds" << read.maxBytes
                                     << "bytes; dropping the selection";
    } else if (result->end == ClipboardPipeReader::End::Failed) {
        qCWarning(lcClipboardDevice) << "clipboard read failed for" << read.mimeType << ":" << strerror(result->error);
    }
    // Last, because a slot can delete the device.
    report(owner, read, result->end == ClipboardPipeReader::End::Complete, result->data);
}

void ClipboardDevice::Private::report(ClipboardDevice* device, const PendingRead& read, bool ok, const QByteArray& data)
{
    if (read.hasId) {
        Q_EMIT device->readFinished(read.id, ok, data);
    } else {
        Q_EMIT device->dataReceived(read.mimeType, data);
    }
}

// ─── writes (servicing paste requests) ────────────────────────────────────

void ClipboardDevice::Private::startWrite(const QByteArray& data, int writeFd)
{
    auto ctx = std::make_unique<WriteContext>();
    ctx->data = data;
    ctx->fd = writeFd;
    ctx->notifier = new QSocketNotifier(writeFd, QSocketNotifier::Write, owner);
    WriteContext* raw = ctx.get();
    QObject::connect(ctx->notifier, &QSocketNotifier::activated, owner, [this, raw] {
        const SigpipeBlock noSignal;
        while (raw->offset < raw->data.size()) {
            const qint64 n = ::write(raw->fd, raw->data.constData() + raw->offset, raw->data.size() - raw->offset);
            if (n > 0) {
                raw->offset += n;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && errno == EAGAIN) // == EWOULDBLOCK on Linux
                return; // pipe full: wait for the next writability edge
            // Reader went away (EPIPE) or hard error: stop. The pipe closes, and the
            // reader has no other sign that the content is not complete.
            const QByteArray reason = strerror(errno);
            qCWarning(lcClipboardDevice).nospace()
                << "the write of " << raw->mimeType << " stopped after " << raw->offset << " of " << raw->data.size()
                << " bytes: " << reason.constData();
            break;
        }
        finishWrite(raw);
    });
    writes.push_back(std::move(ctx));
}

void ClipboardDevice::Private::finishWrite(WriteContext* ctx)
{
    if (!ctx)
        return;
    finalizeIo(ctx->fd, ctx->notifier);
    for (std::size_t i = 0; i < writes.size(); ++i) {
        if (writes[i].get() == ctx) {
            std::unique_ptr<WriteContext> removed = std::move(writes[i]);
            if (i + 1 < writes.size()) {
                writes[i] = std::move(writes.back());
            }
            writes.pop_back();
            return;
        }
    }
}

// ─── device events ────────────────────────────────────────────────────────

void ClipboardDevice::Private::handleDataOffer(void* data, struct wl_proxy* offer)
{
    auto* self = static_cast<Private*>(data);
    if (!self || !offer)
        return;
    // The offer's MIME types arrive next, as `offer` events, before `selection`.
    self->pendingOffers.insert(offer, QStringList());
    self->ops->listenOffer(offer, self);
}

void ClipboardDevice::Private::handleSelection(void* data, struct wl_proxy* offer)
{
    auto* self = static_cast<Private*>(data);
    if (!self)
        return;

    // Replace the previous selection's offer (if any).
    if (self->currentOffer && self->currentOffer != offer) {
        self->destroyOffer(self->currentOffer);
        self->currentOffer = nullptr;
    }

    // A selection for an offer we never saw via `data_offer` violates the
    // protocol; do not adopt (and so never destroy) an offer we do not own.
    if (offer && !self->pendingOffers.contains(offer)) {
        qCWarning(lcClipboardDevice) << "selection for an unknown offer; ignoring";
        offer = nullptr;
    }

    if (!offer) {
        // Selection cleared (or the anomalous case above).
        self->clearPendingOffers(nullptr);
        self->currentOffer = nullptr;
        self->currentMimes.clear();
        Q_EMIT self->owner->selectionChanged(QStringList());
        return;
    }

    self->currentMimes = self->pendingOffers.take(offer); // claim its mimes + remove its pending slot
    self->clearPendingOffers(offer); // destroy any other still-pending offers
    self->currentOffer = offer;
    // A copy, because a slot can delete the device, or bring the next selection with the flush of a read.
    const QStringList mimeTypes = self->currentMimes;
    Q_EMIT self->owner->selectionChanged(mimeTypes);
}

void ClipboardDevice::Private::handleFinished(void* data)
{
    // The compositor invalidated this device (e.g. the seat went away). Tear it
    // down; a fresh selection event stream would require a new device.
    auto* self = static_cast<Private*>(data);
    if (!self)
        return;

    // Each read must have its answer also now, or a consumer with one read at a time
    // (the history model) would wait forever. The reads go to a list that outlives
    // the teardown, and where cancelRead() still finds them.
    self->endedReads.insert(self->endedReads.end(), self->reads.begin(), self->reads.end());

    // Teardown first, so these failure emits — and any read the consumer issues
    // in response — see a torn-down device (no current offer) and resolve
    // immediately rather than touching the proxy we just destroyed.
    self->teardownDevice();

    // A slot can delete the device, and self with it.
    const QPointer<ClipboardDevice> guard(self->owner);
    Q_EMIT guard->selectionChanged(QStringList());
    while (guard && !self->endedReads.empty()) {
        const PendingRead read = self->endedReads.front();
        self->endedReads.erase(self->endedReads.begin());
        report(guard, read, false, QByteArray());
    }
}

void ClipboardDevice::Private::handleOfferMime(void* data, struct wl_proxy* offer, const char* mimeType)
{
    auto* self = static_cast<Private*>(data);
    if (!self || !mimeType)
        return;
    auto it = self->pendingOffers.find(offer);
    if (it != self->pendingOffers.end())
        it->append(QString::fromUtf8(mimeType));
}

// ─── source events (we own the selection) ─────────────────────────────────

void ClipboardDevice::Private::handleSend(void* data, const char* mimeType, int32_t fd)
{
    auto* self = static_cast<Private*>(data);
    if (!self) {
        ::close(fd);
        return;
    }
    const QString mime = QString::fromUtf8(mimeType);
    const QByteArray bytes = self->sourceData.value(mime);
    // The async write path depends on a non-blocking fd; a blocking write on a
    // full pipe would stall the GUI thread. If we cannot make it non-blocking,
    // fail the paste cleanly rather than risk blocking the event loop.
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags == -1 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
        qCWarning(lcClipboardDevice) << "could not set the paste fd non-blocking; dropping the transfer";
        ::close(fd);
        return;
    }
    self->startWrite(bytes, fd);
    self->writes.back()->mimeType = mime; // for the log
}

void ClipboardDevice::Private::handleCancelled(void* data)
{
    // Another client took the selection; our source is dead.
    auto* self = static_cast<Private*>(data);
    if (!self)
        return;
    self->destroySource();
}

// ─── public surface ───────────────────────────────────────────────────────

ClipboardDevice::ClipboardDevice(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->ensureDevice();
}

ClipboardDevice::~ClipboardDevice()
{
    d->teardownDevice();
}

bool ClipboardDevice::isSupported()
{
    return Private::availableOps() != nullptr;
}

QStringList ClipboardDevice::mimeTypes() const
{
    return d->currentMimes;
}

void ClipboardDevice::receive(const QString& mimeType)
{
    if (!d->startRead(mimeType, kMaxReadBytes, false)) {
        Q_EMIT dataReceived(mimeType, QByteArray());
        return;
    }
    // Last: the flush also dispatches events, so a slot can run here, or the device can end.
    d->flush();
}

std::expected<quint64, QString> ClipboardDevice::read(const QString& mimeType, qint64 maxBytes)
{
    if (maxBytes < 0)
        return std::unexpected(QStringLiteral("The limit is below zero."));
    const std::expected<quint64, QString> id = d->startRead(mimeType, std::min(maxBytes, kMaxReadBytes), true);
    if (id)
        d->sendRequests();
    return id;
}

void ClipboardDevice::cancelRead(quint64 id)
{
    const auto isIt = [id](const PendingRead& read) {
        return read.hasId && read.id == id;
    };
    if (std::erase_if(d->reads, isIt) > 0) {
        d->reader->cancel(id);
    } else {
        std::erase_if(d->endedReads, isIt);
    }
}

bool ClipboardDevice::ownsSelection() const
{
    return d->source != nullptr;
}

void ClipboardDevice::clearSelection()
{
    if (!d->source)
        return;
    // The compositor clears the selection with its source. A request for an empty
    // selection would also take away the one of a client that was faster.
    d->destroySource();
    d->sendRequests();
}

void ClipboardDevice::setSelection(const QMap<QString, QByteArray>& data)
{
    d->ensureDevice();
    if (!d->device)
        return;
    // The source must come from the manager of the device's own protocol.
    auto* integration = LayerShellIntegration::instance();
    struct wl_proxy* manager = integration ? d->ops->manager(integration) : nullptr;
    if (!manager || data.isEmpty())
        return;

    struct wl_proxy* const next = d->ops->createSource(manager, d.get());
    if (!next)
        return;
    for (auto it = data.constBegin(); it != data.constEnd(); ++it)
        d->ops->offerMime(next, it.key().toUtf8().constData());
    d->ops->setSelection(d->device, next);
    // The old source ends after the new selection is there. In the other order, each
    // client would see an empty clipboard between them.
    d->destroySource();
    d->source = next;
    d->sourceData = data;
    d->flush();
}

} // namespace PhosphorWayland
