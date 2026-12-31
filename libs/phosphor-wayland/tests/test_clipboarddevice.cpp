// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// ClipboardDevice with the real Wayland platform plugin of Qt against an in-process server. The server is the only
// clipboard here: no test reads or writes the one of the session. Qt waits for the server when it starts, so the server
// runs in a thread of its own.
//
// CMake builds this file three times: for ext-data-control, and with TEST_WLR_DATA_CONTROL for the older
// wlr-data-control. Both protocols have the same requests and events in the same order, so the server uses the types
// and the functions of ext for both, and only the names of the interfaces are different. A third build has
// TEST_QT_DATA_CONTROL too, and there the clipboard of Qt itself also uses the server, from Qt 6.12 on.

#include <PhosphorWayland/ClipboardDevice.h>

#include "ext-data-control-v1-server-protocol.h"
#include "ext-session-lock-v1-server-protocol.h"
#include "wlr-data-control-unstable-v1-server-protocol.h"

#include <QClipboard>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QVersionNumber>

#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

using PhosphorWayland::ClipboardDevice;

namespace {

using SendMessage = ssize_t (*)(int, const msghdr*, int);
const SendMessage s_realSend = reinterpret_cast<SendMessage>(::dlsym(RTLD_NEXT, "sendmsg"));
/// The error of each message that carries a file. Zero: the system sends it.
std::atomic<int> s_errorForFiles = 0;
std::atomic<int> s_refusedSends = 0;

using Contents = QMap<QString, QByteArray>;

const QString Plain = QStringLiteral("text/plain");
const QString List = QStringLiteral("text/uri-list");
const QString Png = QStringLiteral("image/png");
// Much more than a pipe holds.
constexpr qsizetype Large = 1024 * 1024;

#ifdef TEST_WLR_DATA_CONTROL
constexpr int ProtocolVersion = 2;
const wl_interface& ManagerInterface = zwlr_data_control_manager_v1_interface;
const wl_interface& DeviceInterface = zwlr_data_control_device_v1_interface;
const wl_interface& SourceInterface = zwlr_data_control_source_v1_interface;
const wl_interface& OfferInterface = zwlr_data_control_offer_v1_interface;
static_assert(ZWLR_DATA_CONTROL_DEVICE_V1_DATA_OFFER == EXT_DATA_CONTROL_DEVICE_V1_DATA_OFFER);
static_assert(ZWLR_DATA_CONTROL_DEVICE_V1_SELECTION == EXT_DATA_CONTROL_DEVICE_V1_SELECTION);
static_assert(ZWLR_DATA_CONTROL_DEVICE_V1_FINISHED == EXT_DATA_CONTROL_DEVICE_V1_FINISHED);
static_assert(ZWLR_DATA_CONTROL_DEVICE_V1_PRIMARY_SELECTION == EXT_DATA_CONTROL_DEVICE_V1_PRIMARY_SELECTION);
static_assert(ZWLR_DATA_CONTROL_SOURCE_V1_SEND == EXT_DATA_CONTROL_SOURCE_V1_SEND);
static_assert(ZWLR_DATA_CONTROL_SOURCE_V1_CANCELLED == EXT_DATA_CONTROL_SOURCE_V1_CANCELLED);
static_assert(ZWLR_DATA_CONTROL_OFFER_V1_OFFER == EXT_DATA_CONTROL_OFFER_V1_OFFER);
#else
constexpr int ProtocolVersion = 1;
const wl_interface& ManagerInterface = ext_data_control_manager_v1_interface;
const wl_interface& DeviceInterface = ext_data_control_device_v1_interface;
const wl_interface& SourceInterface = ext_data_control_source_v1_interface;
const wl_interface& OfferInterface = ext_data_control_offer_v1_interface;
#endif

/// A write of the test to a pipe that nobody reads gives an error in this thread, and does not end the program. The
/// thread of the device keeps the signal, because a write of the device must be safe without help.
void blockPipeSignal()
{
    sigset_t pipe;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe, nullptr);
}

/// A compositor with one clipboard. A mutex guards all state: the server thread holds it while it dispatches, and the
/// test holds it in each call.
class ClipboardServer
{
public:
    ClipboardServer()
    {
        m_display = wl_display_create();
        wl_display_init_shm(m_display);
        wl_global_create(m_display, &wl_compositor_interface, 4, this, &bindCompositor);
        wl_global_create(m_display, &wl_output_interface, 2, this, &bindOutput);
        wl_global_create(m_display, &wl_seat_interface, 5, this, &bindSeat);
        // The shell integration needs one of the shell protocols, or it does not start.
        wl_global_create(m_display, &ext_session_lock_manager_v1_interface, 1, this, &bindLockManager);
        wl_global_create(m_display, &ManagerInterface, ProtocolVersion, this, &bindManager);
    }

    ClipboardServer(const ClipboardServer&) = delete;
    ClipboardServer& operator=(const ClipboardServer&) = delete;

    ~ClipboardServer()
    {
        m_stop = true;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        wl_display_destroy_clients(m_display);
        wl_display_destroy(m_display);
        m_goOn.release();
        for (std::thread& writer : m_writers) {
            writer.join();
        }
    }

    /// Connect a client and start the thread. Returns the socket for WAYLAND_SOCKET, or -1.
    int start()
    {
        int fds[2];
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) {
            return -1;
        }
        if (!wl_client_create(m_display, fds[0])) {
            return -1;
        }
        m_thread = std::thread([this] {
            blockPipeSignal();
            pollfd pfd{.fd = wl_event_loop_get_fd(wl_display_get_event_loop(m_display)),
                       .events = POLLIN,
                       .revents = 0};
            while (!m_stop) {
                ::poll(&pfd, 1, 5);
                const std::scoped_lock lock(m_mutex);
                wl_event_loop_dispatch(wl_display_get_event_loop(m_display), 0);
                wl_display_flush_clients(m_display);
            }
        });
        return fds[1];
    }

    /// Another client takes the clipboard.
    void copyFromAnotherClient(const Contents& contents)
    {
        const std::scoped_lock lock(m_mutex);
        select(nullptr, contents);
        wl_display_flush_clients(m_display);
    }

    /// The other client sends one byte of the next read, and the rest after goOn().
    void stopInNextRead()
    {
        const std::scoped_lock lock(m_mutex);
        m_nextStops = true;
    }

    void goOn()
    {
        m_goOn.release();
    }

    /// The test itself is the program that answers the next read. handedOver() gives its end of the pipe, or -1.
    void handOverNextRead()
    {
        const std::scoped_lock lock(m_mutex);
        m_nextIsHandedOver = true;
        m_handedOver = -1;
    }

    int handedOver()
    {
        const std::scoped_lock lock(m_mutex);
        return m_handedOver;
    }

    /// Another client asks for the content of the device. Returns the end of the pipe where it comes, or -1.
    int paste(const QString& type)
    {
        const std::scoped_lock lock(m_mutex);
        int fds[2];
        if (!m_source || ::pipe2(fds, O_CLOEXEC) != 0) {
            return -1;
        }
        ::fcntl(fds[0], F_SETFL, O_NONBLOCK);
        ext_data_control_source_v1_send_send(m_source, type.toUtf8().constData(), fds[1]);
        ::close(fds[1]);
        wl_display_flush_clients(m_display);
        return fds[0];
    }

    /// The user marks a text, which is the primary selection.
    void mark()
    {
        const std::scoped_lock lock(m_mutex);
        for (wl_resource* const device : m_devices) {
            ext_data_control_device_v1_send_primary_selection(device, makeOffer(device, {Plain}));
        }
        wl_display_flush_clients(m_display);
    }

    /// The types of the clipboard, or nothing when it is empty.
    std::optional<QStringList> clipboard()
    {
        const std::scoped_lock lock(m_mutex);
        return isEmpty() ? std::nullopt : std::optional(types());
    }

    /// The offers that the clients still hold.
    int offers()
    {
        const std::scoped_lock lock(m_mutex);
        return m_offers;
    }

    /// The seat goes away.
    void finishDevices()
    {
        const std::scoped_lock lock(m_mutex);
        for (wl_resource* const device : m_devices) {
            ext_data_control_device_v1_send_finished(device);
        }
        wl_display_flush_clients(m_display);
    }

private:
    struct Source
    {
        ClipboardServer* server = nullptr;
        QStringList types;
    };
    struct Offer
    {
        ClipboardServer* server = nullptr;
        quint64 serial = 0;
    };

    template<typename T>
    static T* dataOf(wl_resource* resource)
    {
        return static_cast<T*>(wl_resource_get_user_data(resource));
    }

    static void destroyResource(wl_client*, wl_resource* resource)
    {
        wl_resource_destroy(resource);
    }

    bool isEmpty() const
    {
        return !m_source && m_foreign.isEmpty();
    }

    QStringList types() const
    {
        return m_source ? dataOf<Source>(m_source)->types : m_foreign.keys();
    }

    void select(wl_resource* source, const Contents& foreign)
    {
        wl_resource* const old = std::exchange(m_source, source);
        m_foreign = foreign;
        // An offer of an old selection gives no data any more.
        ++m_serial;
        if (old && old != source) {
            ext_data_control_source_v1_send_cancelled(old);
        }
        for (wl_resource* const device : m_devices) {
            announce(device);
        }
    }

    void announce(wl_resource* device)
    {
        if (isEmpty()) {
            ext_data_control_device_v1_send_selection(device, nullptr);
            return;
        }
        ext_data_control_device_v1_send_selection(device, makeOffer(device, types()));
    }

    wl_resource* makeOffer(wl_resource* device, const QStringList& offered)
    {
        static const struct ext_data_control_offer_v1_interface kOffer = {
            .receive =
                [](wl_client*, wl_resource* resource, const char* type, int32_t fd) {
                    const auto* const offer = dataOf<Offer>(resource);
                    offer->server->serve(offer->serial, type, fd);
                },
            .destroy = destroyResource,
        };
        wl_resource* const offer = wl_resource_create(wl_resource_get_client(device), &OfferInterface, 1, 0);
        ++m_offers;
        wl_resource_set_implementation(offer, &kOffer, new Offer{this, m_serial}, [](wl_resource* dying) {
            const std::unique_ptr<Offer> gone(dataOf<Offer>(dying));
            --gone->server->m_offers;
        });
        ext_data_control_device_v1_send_data_offer(device, offer);
        for (const QString& type : offered) {
            ext_data_control_offer_v1_send_offer(offer, type.toUtf8().constData());
        }
        return offer;
    }

    void serve(quint64 serial, const char* type, int fd)
    {
        if (serial == m_serial && m_source) {
            ext_data_control_source_v1_send_send(m_source, type, fd);
        } else if (serial == m_serial && std::exchange(m_nextIsHandedOver, false)) {
            m_handedOver = fd;
            return;
        } else if (serial == m_serial) {
            // As a simple program does it: it writes until a write fails.
            const bool stops = std::exchange(m_nextStops, false);
            m_writers.emplace_back([this, fd, stops, data = m_foreign.value(QString::fromUtf8(type))] {
                blockPipeSignal();
                for (qsizetype done = 0; done < data.size();) {
                    if (stops && done == 1) {
                        m_goOn.acquire();
                    }
                    const qsizetype part = stops && done == 0 ? 1 : data.size() - done;
                    const ssize_t n = ::write(fd, data.constData() + done, static_cast<std::size_t>(part));
                    if (n <= 0) {
                        break;
                    }
                    done += n;
                }
                ::close(fd);
            });
            return;
        }
        ::close(fd);
    }

    static void createSource(wl_client* client, wl_resource* manager, uint32_t id)
    {
        static const struct ext_data_control_source_v1_interface kSource = {
            .offer =
                [](wl_client*, wl_resource* resource, const char* type) {
                    dataOf<Source>(resource)->types.append(QString::fromUtf8(type));
                },
            .destroy = destroyResource,
        };
        wl_resource* const source = wl_resource_create(client, &SourceInterface, 1, id);
        wl_resource_set_implementation(source, &kSource, new Source{dataOf<ClipboardServer>(manager), {}},
                                       [](wl_resource* dying) {
                                           const std::unique_ptr<Source> gone(dataOf<Source>(dying));
                                           if (gone->server->m_source == dying) {
                                               gone->server->m_source = nullptr;
                                               gone->server->select(nullptr, {});
                                           }
                                       });
    }

    static void getDevice(wl_client* client, wl_resource* manager, uint32_t id, wl_resource*)
    {
        static const struct ext_data_control_device_v1_interface kDevice = {
            .set_selection =
                [](wl_client*, wl_resource* resource, wl_resource* source) {
                    dataOf<ClipboardServer>(resource)->select(source, {});
                },
            .destroy = destroyResource,
            .set_primary_selection = [](wl_client*, wl_resource*, wl_resource*) { },
        };
        auto* const server = dataOf<ClipboardServer>(manager);
        wl_resource* const device = wl_resource_create(client, &DeviceInterface, wl_resource_get_version(manager), id);
        wl_resource_set_implementation(device, &kDevice, server, [](wl_resource* dying) {
            std::erase(dataOf<ClipboardServer>(dying)->m_devices, dying);
        });
        server->m_devices.push_back(device);
        server->announce(device);
    }

    static void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct ext_data_control_manager_v1_interface kManager = {
            .create_data_source = createSource,
            .get_data_device = getDevice,
            .destroy = destroyResource,
        };
        wl_resource* const resource = wl_resource_create(client, &ManagerInterface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kManager, data, nullptr);
    }

    // Qt needs these globals to start. The tests show no window.
    static void bindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct wl_compositor_interface kCompositor = []() {
            struct wl_compositor_interface i{};
            i.create_surface = [](wl_client* c, wl_resource*, uint32_t) {
                wl_client_post_implementation_error(c, "this server shows no window");
            };
            i.create_region = i.create_surface;
            return i;
        }();
        wl_resource* const resource =
            wl_resource_create(client, &wl_compositor_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kCompositor, data, nullptr);
    }

    static void bindOutput(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        wl_resource* const output = wl_resource_create(client, &wl_output_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(output, nullptr, nullptr, nullptr);
        wl_output_send_geometry(output, 0, 0, 520, 290, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Test", "Test",
                                WL_OUTPUT_TRANSFORM_NORMAL);
        wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT, 1920, 1080, 60000);
        wl_output_send_done(output);
    }

    static void bindSeat(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        static const struct wl_seat_interface kSeat = {
            .get_pointer = [](wl_client*, wl_resource*, uint32_t) { },
            .get_keyboard = [](wl_client*, wl_resource*, uint32_t) { },
            .get_touch = [](wl_client*, wl_resource*, uint32_t) { },
            .release = destroyResource,
        };
        wl_resource* const seat = wl_resource_create(client, &wl_seat_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(seat, &kSeat, nullptr, nullptr);
        wl_seat_send_capabilities(seat, 0);
    }

    static void bindLockManager(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        static const struct ext_session_lock_manager_v1_interface kManager = {
            .destroy = destroyResource,
            .lock = [](wl_client*, wl_resource*, uint32_t) { },
        };
        wl_resource* const resource =
            wl_resource_create(client, &ext_session_lock_manager_v1_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kManager, nullptr, nullptr);
    }

    std::mutex m_mutex;
    std::atomic<bool> m_stop = false;
    std::thread m_thread;
    wl_display* m_display = nullptr;
    std::vector<wl_resource*> m_devices;
    wl_resource* m_source = nullptr;
    Contents m_foreign;
    quint64 m_serial = 0;
    int m_offers = 0;
    bool m_nextIsHandedOver = false;
    int m_handedOver = -1;
    bool m_nextStops = false;
    std::counting_semaphore<> m_goOn{0};
    std::vector<std::thread> m_writers;
};

ClipboardServer* s_server = nullptr;

/// Takes what is in the pipe now, up to @p size bytes.
QByteArray take(int fd, qsizetype size)
{
    std::array<char, 4096> part{};
    QByteArray data;
    while (data.size() < size) {
        const ssize_t n = ::read(fd, part.data(), std::min<std::size_t>(part.size(), size - data.size()));
        if (n <= 0) {
            break;
        }
        data.append(part.data(), n);
    }
    return data;
}

/// Takes @p size bytes while the event loop runs, or what came when the time is over.
QByteArray takeAll(int fd, qsizetype size)
{
    QByteArray data;
    const QDeadlineTimer limit(std::chrono::seconds(20));
    while (data.size() < size && !limit.hasExpired()) {
        data += take(fd, size - data.size());
        QCoreApplication::processEvents();
    }
    return data;
}

/// Content where each part is different, so that a lost or a repeated part shows.
QByteArray pattern(qsizetype size)
{
    QByteArray data(size, Qt::Uninitialized);
    for (qsizetype i = 0; i < size; ++i) {
        data[i] = static_cast<char>((i * 31 + (i >> 8)) & 0xff);
    }
    return data;
}

/// Writes @p data in this thread with no event loop, as Qt does it for its own clipboard. Returns how much it wrote
/// before nobody made room for 10 seconds.
qsizetype writeAndWait(int fd, const QByteArray& data)
{
    ::fcntl(fd, F_SETFL, O_NONBLOCK);
    qsizetype done = 0;
    while (done < data.size()) {
        pollfd room{.fd = fd, .events = POLLOUT, .revents = 0};
        if (::poll(&room, 1, 10000) != 1) {
            break;
        }
        const ssize_t n = ::write(fd, data.constData() + done, static_cast<std::size_t>(data.size() - done));
        if (n < 0 && errno != EAGAIN) {
            break;
        }
        done += std::max<ssize_t>(n, 0);
    }
    return done;
}

/// True when nobody can read what goes into @p writeEnd. The thread of the device closes the other end.
bool isUnread(int writeEnd, int milliseconds = 20000)
{
    pollfd end{.fd = writeEnd, .events = 0, .revents = 0};
    return ::poll(&end, 1, milliseconds) == 1 && (end.revents & POLLERR);
}

int openFiles()
{
    return static_cast<int>(
        QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot).size());
}

/// The folders in /proc of the threads that read for a device.
QStringList readerThreads()
{
    QStringList found;
    const QDir tasks(QStringLiteral("/proc/self/task"));
    for (const QString& id : tasks.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile name(tasks.filePath(id + QStringLiteral("/comm")));
        if (name.open(QIODevice::ReadOnly) && name.readAll().trimmed() == "clipboard-read") {
            found.append(tasks.filePath(id));
        }
    }
    return found;
}

/// Wait until the server has all requests of the client and the client has handled the answers.
void settle()
{
    wl_display* const display = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()->display();
    for (int i = 0; i < 3; ++i) {
        QCoreApplication::processEvents();
        wl_display_roundtrip(display);
    }
    QCoreApplication::processEvents();
}

/// Wait until the client has the events that the server sent, and leave them in the queue of the thread of the device.
void queueEvents()
{
    wl_display* const display = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()->display();
    wl_event_queue* const queue = wl_display_create_queue(display);
    wl_display_roundtrip_queue(display, queue);
    wl_event_queue_destroy(queue);
}

} // namespace

#ifdef TEST_QT_DATA_CONTROL
/// Qt 6.12.1 never frees the data control manager that it makes with its switch. The other builds check for leaks.
extern "C" Q_DECL_EXPORT int __lsan_is_turned_off()
{
    return 1;
}
#endif

/// The libraries call this one in place of the one of the system.
extern "C" __attribute__((visibility("default"))) ssize_t sendmsg(int socket, const msghdr* message, int flags)
{
    const int error = message->msg_controllen > 0 ? s_errorForFiles.load() : 0;
    if (error != 0) {
        ++s_refusedSends;
        errno = error;
        return -1;
    }
    return s_realSend(socket, message, flags);
}

class TestClipboardDevice : public QObject
{
    Q_OBJECT

private:
    /// A read when the system gives no more of @p resource, and one after that.
    void tryWithout(__rlimit_resource resource)
    {
        const int files = openFiles();
        rlimit before{};
        QCOMPARE(::getrlimit(resource, &before), 0);
        const auto restore = qScopeGuard([&before, resource] {
            ::setrlimit(resource, &before);
        });
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("text/plain.*no thread")));
        rlimit none = before;
        none.rlim_cur = 0;
        QCOMPARE(::setrlimit(resource, &none), 0);
        m_device->receive(Plain);
        QCOMPARE(::setrlimit(resource, &before), 0);
        QCOMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        QCOMPARE(openFiles(), files);
        m_device->receive(Plain);
        QTRY_COMPARE(received.count(), 2);
        QCOMPARE(received.at(1), QVariantList({Plain, QByteArray("words")}));
    }

    /// Starts a read where the test is the program that answers. Returns its end of the pipe, or -1.
    template<typename Start>
    int handOver(Start start)
    {
        s_server->handOverNextRead();
        start();
        int fd = -1;
        const QDeadlineTimer limit(std::chrono::seconds(20));
        // No event loop, so that no result comes here.
        while ((fd = s_server->handedOver()) < 0 && !limit.hasExpired()) {
            std::this_thread::yield();
        }
        return fd;
    }

    /// The same with read(), which gives its number in @p id, or 0.
    int handOverRead(quint64& id, const QString& type = Plain, qint64 maxBytes = 100)
    {
        return handOver([&] {
            id = m_device->read(type, maxBytes).value_or(0);
        });
    }

    static void answer(int fd, const QByteArray& data)
    {
        QCOMPARE(::write(fd, data.constData(), static_cast<std::size_t>(data.size())), ssize_t(data.size()));
        ::close(fd);
    }

    std::unique_ptr<ClipboardDevice> m_device;

private Q_SLOTS:
    void initTestCase()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("wayland"));
        QTRY_VERIFY(ClipboardDevice::isSupported());
    }

    void init()
    {
        s_server->copyFromAnotherClient({{Plain, "words"}, {List, "file:///a"}});
        m_device = std::make_unique<ClipboardDevice>();
        QTRY_COMPARE(m_device->mimeTypes(), QStringList({Plain, List}));
    }

    void cleanup()
    {
        m_device.reset();
        settle();
    }

    void theContentOfAnotherClient()
    {
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        m_device->receive(Plain);
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray("words")}));
        m_device->receive(Png);
        QCOMPARE(received.count(), 2);
        QCOMPARE(received.at(1), QVariantList({Png, QByteArray()}));
    }

    /// The system answers a write to a pipe that nobody reads with SIGPIPE, which ends a program.
    void aReaderThatGoesAway()
    {
        struct sigaction before{};
        struct sigaction usual{};
        usual.sa_handler = SIG_DFL;
        ::sigaction(SIGPIPE, &usual, &before);
        const auto restore = qScopeGuard([&before] {
            ::sigaction(SIGPIPE, &before, nullptr);
        });
        m_device->setSelection({{Plain, QByteArray(Large, 'a')}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Plain));
        const int early = s_server->paste(Plain);
        QVERIFY(early >= 0);
        QTRY_COMPARE(take(early, 1).size(), 1);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("text/plain.*stopped")));
        ::close(early);
        settle();

        sigset_t signals;
        sigemptyset(&signals);
        ::sigpending(&signals);
        QCOMPARE(sigismember(&signals, SIGPIPE), 0);
        pthread_sigmask(SIG_BLOCK, nullptr, &signals);
        QCOMPARE(sigismember(&signals, SIGPIPE), 0);
        // The next reader gets all.
        const int next = s_server->paste(Plain);
        const auto close = qScopeGuard([next] {
            ::close(next);
        });
        QCOMPARE(takeAll(next, Large).size(), Large);
    }

    /// A program asks for the content and does not take it. The thread of the device must not wait for it.
    void aReaderThatDoesNotRead()
    {
        m_device->setSelection({{Plain, QByteArray(Large, 'a')}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Plain));
        const int stuck = s_server->paste(Plain);
        QVERIFY(stuck >= 0);
        const auto close = qScopeGuard([stuck] {
            ::close(stuck);
        });
        settle();
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        s_server->copyFromAnotherClient({{List, "new"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        m_device->receive(List);
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0).at(1).toByteArray(), QByteArray("new"));
        // The slow reader still gets all of the old content.
        QCOMPARE(takeAll(stuck, Large).size(), Large);
    }

    /// A program stops in the middle of its content. The thread of the device must not wait for it.
    void aSourceThatStops()
    {
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        s_server->stopInNextRead();
        m_device->receive(Plain);
        settle();
        s_server->copyFromAnotherClient({{List, "new"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        m_device->receive(List);
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({List, QByteArray("new")}));
        s_server->goOn();
        QTRY_COMPARE(received.count(), 2);
        QCOMPARE(received.at(1), QVariantList({Plain, QByteArray("words")}));
    }

    void aContentFromTheThreadOfTheDevice_data()
    {
        QTest::addColumn<qsizetype>("size");
        QTest::newRow("65 KiB") << qsizetype(65 * 1024);
        QTest::newRow("1 MiB") << Large;
        QTest::newRow("20 MiB") << 20 * Large;
    }

    /// The program of the device can own the clipboard through Qt, which writes in the thread of the device.
    void aContentFromTheThreadOfTheDevice()
    {
        QFETCH(const qsizetype, size);
        const QByteArray content = pattern(size);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        s_server->handOverNextRead();
        m_device->receive(Plain);
        int fd = -1;
        QTRY_VERIFY((fd = s_server->handedOver()) >= 0);
        const qsizetype written = writeAndWait(fd, content);
        ::close(fd);
        QCOMPARE(written, size);
        QTRY_COMPARE(received.count(), 1);
        QVERIFY(received.at(0).at(1).toByteArray() == content);
    }

    void theOwnClipboardOfQt_data()
    {
        aContentFromTheThreadOfTheDevice_data();
    }

    void theOwnClipboardOfQt()
    {
#ifndef TEST_QT_DATA_CONTROL
        QSKIP("The clipboard of Qt uses this server only with its switch.");
#endif
        if (QVersionNumber::fromString(QString::fromLatin1(qVersion())) < QVersionNumber(6, 12)) {
            QSKIP("This Qt has no data control.");
        }
        QFETCH(const qsizetype, size);
        const QString type = QStringLiteral("application/x-test");
        const QByteArray content = pattern(size);
        auto* const data = new QMimeData;
        data->setData(type, content);
        QGuiApplication::clipboard()->setMimeData(data);
        QTRY_VERIFY(m_device->mimeTypes().contains(type));
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        m_device->receive(type);
        QTRY_COMPARE(received.count(), 1);
        QVERIFY(received.at(0).at(1).toByteArray() == content);
    }

    /// A caller that has one read at a time gets the old content first, and then only the last of the new ones.
    void aSelectionThatChangesInARead_data()
    {
        QTest::addColumn<int>("changes");
        QTest::newRow("once") << 1;
        QTest::newRow("twice") << 2;
    }

    void aSelectionThatChangesInARead()
    {
        QFETCH(const int, changes);
        QStringList seen;
        bool isReading = true;
        bool isChanged = false;
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this, [&] {
            seen.append(QStringLiteral("changed"));
            isChanged = true;
        });
        connect(m_device.get(), &ClipboardDevice::dataReceived, this, [&](const QString& type, const QByteArray& data) {
            seen.append(type + QLatin1Char(' ') + QString::fromUtf8(data));
            isReading = std::exchange(isChanged, false);
            if (isReading) {
                m_device->receive(Plain);
            }
        });
        s_server->stopInNextRead();
        m_device->receive(Plain);
        settle();
        for (int i = 1; i <= changes; ++i) {
            s_server->copyFromAnotherClient({{Plain, "new " + QByteArray::number(i)}});
            QTRY_COMPARE(seen.size(), i);
        }
        s_server->goOn();
        QTRY_VERIFY(!isReading);
        settle();
        QStringList expected(changes, QStringLiteral("changed"));
        expected << QStringLiteral("text/plain words") << QStringLiteral("text/plain new %1").arg(changes);
        QCOMPARE(seen, expected);
    }

    void aSourceThatSendsNothing()
    {
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        s_server->handOverNextRead();
        m_device->receive(Plain);
        int fd = -1;
        QTRY_VERIFY((fd = s_server->handedOver()) >= 0);
        ::close(fd);
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        settle();
        QCOMPARE(received.count(), 1);
    }

    void aSourceThatSendsTooMuch_data()
    {
        QTest::addColumn<bool>("hasId");
        QTest::newRow("receive") << false;
        QTest::newRow("read") << true;
    }

    /// The limit of a read is 100 MiB, also when the caller asks for more.
    void aSourceThatSendsTooMuch()
    {
        QFETCH(const bool, hasId);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        quint64 id = 0;
        const int fd = hasId ? handOverRead(id, Plain, std::numeric_limits<qint64>::max()) : handOver([this] {
            m_device->receive(Plain);
        });
        QVERIFY(fd >= 0);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("text/plain.*exceeds")));
        qsizetype written = 0;
        std::thread([&written, fd] {
            blockPipeSignal();
            const QByteArray part(Large, 'a');
            for (int i = 0; i < 102 && written == i * Large; ++i) {
                written += writeAndWait(fd, part);
            }
        }).join();
        ::close(fd);
        QVERIFY(written > 100 * Large);
        QVERIFY(written < 101 * Large);
        QTRY_COMPARE(received.count() + finished.count(), 1);
        if (hasId) {
            QCOMPARE(finished.at(0), QVariantList({id, false, QByteArray()}));
        } else {
            QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        }
    }

    /// The source of one read never writes, and the one of the other read stops in the middle.
    void aDeviceThatEndsInARead()
    {
        const int files = openFiles();
        int calls = 0;
        connect(m_device.get(), &ClipboardDevice::dataReceived, this, [&calls] {
            ++calls;
        });
        s_server->handOverNextRead();
        m_device->receive(Plain);
        int silent = -1;
        QTRY_VERIFY((silent = s_server->handedOver()) >= 0);
        s_server->handOverNextRead();
        m_device->receive(List);
        int stopped = -1;
        QTRY_VERIFY((stopped = s_server->handedOver()) >= 0);
        QCOMPARE(writeAndWait(stopped, "begin"), 5);
        settle();
        QTRY_COMPARE(readerThreads().size(), 1);

        QElapsedTimer time;
        time.start();
        m_device.reset();
        QVERIFY(time.elapsed() < 10000);
        QTRY_COMPARE(readerThreads(), QStringList());
        // The device closed its ends, so each program sees that nobody reads.
        for (const int fd : {silent, stopped}) {
            pollfd end{.fd = fd, .events = 0, .revents = 0};
            QCOMPARE(::poll(&end, 1, 0), 1);
            QVERIFY(end.revents & POLLERR);
            ::close(fd);
        }
        settle();
        QCOMPARE(calls, 0);
        QCOMPARE(openFiles(), files);
    }

    /// The read ended, but the device ends before the event loop runs.
    void aDeviceThatEndsBeforeItsSignal()
    {
        const int files = openFiles();
        int calls = 0;
        connect(m_device.get(), &ClipboardDevice::dataReceived, this, [&calls] {
            ++calls;
        });
        s_server->handOverNextRead();
        m_device->receive(Plain);
        int fd = -1;
        const QDeadlineTimer limit(std::chrono::seconds(20));
        while ((fd = s_server->handedOver()) < 0 && !limit.hasExpired()) {
            std::this_thread::yield();
        }
        QVERIFY(fd >= 0);
        const int filesInRead = openFiles();
        ::close(fd);
        // No event loop runs here. The read ends in its thread, which closes the pipe.
        while (openFiles() > filesInRead - 2 && !limit.hasExpired()) {
            std::this_thread::yield();
        }
        QCOMPARE(openFiles(), filesInRead - 2);
        m_device.reset();
        settle();
        QCOMPARE(calls, 0);
        QCOMPARE(openFiles(), files);
    }

    void aSlotDeletesTheDevice()
    {
        int calls = 0;
        connect(m_device.get(), &ClipboardDevice::dataReceived, this, [this, &calls] {
            ++calls;
            m_device.reset();
        });
        m_device->receive(Plain);
        m_device->receive(List);
        QTRY_COMPARE(calls, 1);
        settle();
        QCOMPARE(calls, 1);
        QTRY_COMPARE(readerThreads(), QStringList());
    }

    /// The slot of the first answer runs an event loop, and the second answer comes in it.
    void aSlotRunsAnEventLoop()
    {
        QStringList seen;
        connect(m_device.get(), &ClipboardDevice::dataReceived, this, [&seen](const QString& type) {
            seen.append(QStringLiteral("begin ") + type);
            const QDeadlineTimer limit(std::chrono::seconds(20));
            while (seen.size() < 2 && !limit.hasExpired()) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
            seen.append(QStringLiteral("end ") + type);
        });
        m_device->receive(Plain);
        m_device->receive(List);
        QTRY_COMPARE(seen.size(), 4);
        QCOMPARE(seen.at(0).mid(6), seen.at(3).mid(4));
        QCOMPARE(seen.at(1).mid(6), seen.at(2).mid(4));
        QVERIFY(seen.at(0) != seen.at(1));
    }

    /// The device handles these events inside of receive(), because the flush of Qt dispatches them.
    void aSeatThatGoesAwayBeforeTheRead()
    {
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        s_server->finishDevices();
        queueEvents();
        QCOMPARE(m_device->mimeTypes(), QStringList({Plain, List}));
        m_device->receive(Plain);
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        settle();
        QCOMPARE(received.count(), 1);
    }

    void aSlotKeepsItsTypesWithoutTheDevice()
    {
        QStringList seen;
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this, [this, &seen](const QStringList& types) {
            m_device.reset();
            seen = types;
        });
        s_server->copyFromAnotherClient({{Plain, "new"}});
        QTRY_VERIFY(!m_device);
        QCOMPARE(seen, QStringList{QString(Plain)});
    }

    void aSlotKeepsItsTypesInARead()
    {
        QStringList seen;
        int changes = 0;
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this,
                [this, &seen, &changes](const QStringList& types) {
                    if (++changes > 1) {
                        return;
                    }
                    // The flush of the read brings the next selection to the device, in this slot.
                    s_server->copyFromAnotherClient({{QStringLiteral("text/html"), "later"}});
                    queueEvents();
                    m_device->receive(Plain);
                    seen = types;
                });
        s_server->copyFromAnotherClient({{Plain, "new"}});
        QTRY_COMPARE(changes, 2);
        QCOMPARE(seen, QStringList{QString(Plain)});
    }

    void aSlotDeletesTheDeviceBeforeTheRead()
    {
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this, [this] {
            m_device.reset();
        });
        s_server->copyFromAnotherClient({{Plain, "new"}});
        queueEvents();
        m_device->receive(Plain);
        QTRY_VERIFY(!m_device);
        QTRY_COMPARE(readerThreads(), QStringList());
    }

    void aSlotDeletesTheDeviceWithTheSeat_data()
    {
        QTest::addColumn<bool>("isFirstSignal");
        QTest::newRow("selectionChanged") << true;
        QTest::newRow("dataReceived") << false;
    }

    void aSlotDeletesTheDeviceWithTheSeat()
    {
        QFETCH(const bool, isFirstSignal);
        int answers = 0;
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this, [this, isFirstSignal] {
            if (isFirstSignal) {
                m_device.reset();
            }
        });
        connect(m_device.get(), &ClipboardDevice::dataReceived, this, [this, &answers] {
            ++answers;
            m_device.reset();
        });
        std::array<int, 2> fds{-1, -1};
        for (int& fd : fds) {
            s_server->handOverNextRead();
            m_device->receive(Plain);
            QTRY_VERIFY((fd = s_server->handedOver()) >= 0);
        }
        s_server->finishDevices();
        QTRY_VERIFY(!m_device);
        settle();
        QCOMPARE(answers, isFirstSignal ? 0 : 1);
        for (const int fd : fds) {
            ::close(fd);
        }
    }

    /// The seat goes away in a read, and the read still has its answer.
    void aSeatThatGoesAway()
    {
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        s_server->handOverNextRead();
        m_device->receive(Plain);
        int fd = -1;
        QTRY_VERIFY((fd = s_server->handedOver()) >= 0);
        const auto close = qScopeGuard([fd] {
            ::close(fd);
        });
        s_server->finishDevices();
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        QCOMPARE(m_device->mimeTypes(), QStringList());
        QTRY_COMPARE(readerThreads(), QStringList());
        settle();
        QCOMPARE(received.count(), 1);
    }

    void theThreadOfTheReads()
    {
        QTRY_COMPARE(readerThreads(), QStringList());
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        m_device->receive(Plain);
        m_device->receive(List);
        QTRY_COMPARE(received.count(), 2);
        QTRY_COMPARE(readerThreads().size(), 1);
        const QStringList threads = readerThreads();
        // A signal of the program goes to another thread, but a fault in this one still reaches its handler.
        QFile status(threads.first() + QStringLiteral("/status"));
        QVERIFY(status.open(QIODevice::ReadOnly));
        const QByteArray all = status.readAll();
        const quint64 blocked = all.mid(all.indexOf("SigBlk:") + 7, 17).trimmed().toULongLong(nullptr, 16);
        for (const int signal : {SIGINT, SIGTERM, SIGHUP, SIGCHLD, SIGUSR1, SIGALRM, SIGPIPE}) {
            QVERIFY(blocked & (quint64(1) << (signal - 1)));
        }
        QVERIFY(!(blocked & (quint64(1) << (SIGSEGV - 1))));
        // The thread of the test keeps its own signals.
        sigset_t own;
        pthread_sigmask(SIG_BLOCK, nullptr, &own);
        QCOMPARE(sigismember(&own, SIGTERM), 0);
    }

    void noFileForTheRead()
    {
        tryWithout(RLIMIT_NOFILE);
    }

    void noThreadForTheRead()
    {
        rlimit before{};
        QCOMPARE(::getrlimit(RLIMIT_NPROC, &before), 0);
        rlimit none = before;
        none.rlim_cur = 0;
        QCOMPARE(::setrlimit(RLIMIT_NPROC, &none), 0);
        pthread_t probe{};
        const int refused = ::pthread_create(
            &probe, nullptr,
            [](void*) -> void* {
                return nullptr;
            },
            nullptr);
        QCOMPARE(::setrlimit(RLIMIT_NPROC, &before), 0);
        if (refused == 0) {
            ::pthread_join(probe, nullptr);
            QSKIP("The system has no limit of threads for this user, for example for root.");
        }
        tryWithout(RLIMIT_NPROC);
    }

    void aReadHasAnId()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        const std::expected<quint64, QString> words = m_device->read(Plain, 100);
        const std::expected<quint64, QString> list = m_device->read(List, 100);
        QVERIFY(words && list);
        QVERIFY(*words != 0 && *list != 0 && *words != *list);
        QTRY_COMPARE(finished.count(), 2);
        QMap<quint64, QByteArray> data;
        for (const QVariantList& arguments : std::as_const(finished)) {
            QVERIFY(arguments.at(1).toBool());
            data.insert(arguments.at(0).toULongLong(), arguments.at(2).toByteArray());
        }
        QCOMPARE(data, (QMap<quint64, QByteArray>{{*words, "words"}, {*list, "file:///a"}}));
        settle();
        QCOMPARE(received.count(), 0);
        QCOMPARE(finished.count(), 2);
    }

    /// Reads with and without an id of the same type at the same time.
    void bothKindsOfReads()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        quint64 first = 0;
        quint64 second = 0;
        const auto receive = [this] {
            m_device->receive(Plain);
        };
        const std::array<int, 4> fds{handOverRead(first), handOver(receive), handOverRead(second), handOver(receive)};
        QVERIFY(first != 0 && second > first);
        // The numbers of receive() inside of the device belong to nobody.
        for (quint64 id = 0; id < second + 10; ++id) {
            if (id != first && id != second) {
                m_device->cancelRead(id);
            }
        }
        for (std::size_t i = 0; i < fds.size(); ++i) {
            QVERIFY(fds[i] >= 0);
            answer(fds[i], "content " + QByteArray::number(i));
        }
        QTRY_COMPARE(finished.count(), 2);
        QTRY_COMPARE(received.count(), 2);
        settle();
        QMap<quint64, QByteArray> data;
        for (const QVariantList& arguments : std::as_const(finished)) {
            data.insert(arguments.at(0).toULongLong(), arguments.at(2).toByteArray());
        }
        QCOMPARE(data, (QMap<quint64, QByteArray>{{first, "content 0"}, {second, "content 2"}}));
        QStringList others;
        for (const QVariantList& arguments : std::as_const(received)) {
            QCOMPARE(arguments.at(0).toString(), Plain);
            others.append(arguments.at(1).toString());
        }
        others.sort();
        QCOMPARE(others, QStringList({QStringLiteral("content 1"), QStringLiteral("content 3")}));
        QCOMPARE(finished.count(), 2);
    }

    void aReadHasALimit_data()
    {
        QTest::addColumn<qint64>("limit");
        QTest::addColumn<bool>("isOk");
        QTest::newRow("the size") << qint64(5) << true;
        QTest::newRow("one less") << qint64(4) << false;
        QTest::newRow("zero") << qint64(0) << false;
    }

    void aReadHasALimit()
    {
        QFETCH(const qint64, limit);
        QFETCH(const bool, isOk);
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        if (!isOk) {
            QTest::ignoreMessage(QtWarningMsg,
                                 QRegularExpression(QStringLiteral("text/plain.*exceeds %1 bytes").arg(limit)));
        }
        quint64 id = 0;
        const int fd = handOverRead(id, Plain, limit);
        QVERIFY(fd >= 0);
        answer(fd, "words");
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0), QVariantList({id, isOk, isOk ? QByteArray("words") : QByteArray()}));
    }

    void aReadThatDoesNotStart()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        const std::expected<quint64, QString> noType = m_device->read(Png, 100);
        QVERIFY(!noType);
        QVERIFY(noType.error().contains(Png));
        const std::expected<quint64, QString> noLimit = m_device->read(Plain, -1);
        QVERIFY(!noLimit);
        QVERIFY(noLimit.error().contains(QStringLiteral("limit")));

        const int files = openFiles();
        rlimit before{};
        QCOMPARE(::getrlimit(RLIMIT_NOFILE, &before), 0);
        rlimit none = before;
        none.rlim_cur = 0;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("text/plain.*no thread")));
        QCOMPARE(::setrlimit(RLIMIT_NOFILE, &none), 0);
        const std::expected<quint64, QString> noFile = m_device->read(Plain, 100);
        QCOMPARE(::setrlimit(RLIMIT_NOFILE, &before), 0);
        QVERIFY(!noFile);
        QVERIFY(!noFile.error().isEmpty());
        QCOMPARE(openFiles(), files);
        settle();
        QCOMPARE(finished.count(), 0);
        QCOMPARE(received.count(), 0);
    }

    void aReadWithFewFiles_data()
    {
        QTest::addColumn<int>("files");
        QTest::addColumn<bool>("isOk");
        QTest::newRow("none") << 0 << false;
        QTest::newRow("one") << 1 << false;
        QTest::newRow("the pipe") << 2 << false;
        QTest::newRow("the pipe and its copy for the compositor") << 3 << true;
    }

    /// The thread is there, but the system gives only some more files. The library of Wayland copies the pipe, and it
    /// ends the connection, and Qt the program, when it gets no file for that.
    ///
    /// No file goes to the server while the limit is low. The kernel compares the limit also with the files that all
    /// programs of the user have on their way. The server has the same limit when it takes the file.
    void aReadWithFewFiles()
    {
        QFETCH(const int, files);
        QFETCH(const bool, isOk);
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        quint64 first = 0;
        const int fd = handOverRead(first);
        QVERIFY(fd >= 0);
        answer(fd, "words");
        QTRY_COMPARE(finished.count(), 1);
        settle();

        // The system gives the lowest free numbers, and the limit is the first number that it does not give.
        const int before = openFiles();
        std::array<int, 3> next{};
        for (int& number : next) {
            number = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            QVERIFY(number >= 0);
        }
        for (const int number : next) {
            ::close(number);
        }
        rlimit usual{};
        QCOMPARE(::getrlimit(RLIMIT_NOFILE, &usual), 0);
        rlimit few = usual;
        few.rlim_cur = files == 0 ? 0 : static_cast<rlim_t>(next[static_cast<std::size_t>(files) - 1]) + 1;
        const auto restore = qScopeGuard([&usual] {
            ::setrlimit(RLIMIT_NOFILE, &usual);
            s_errorForFiles = 0;
        });
        s_refusedSends = 0;
        s_errorForFiles = EAGAIN;
        if (!isOk) {
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("text/plain.*no pipe")));
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("text/plain.*no pipe")));
        }
        QCOMPARE(::setrlimit(RLIMIT_NOFILE, &few), 0);
        const std::expected<quint64, QString> id = m_device->read(Plain, 100);
        if (!isOk) {
            m_device->receive(Plain);
        }
        QCOMPARE(::setrlimit(RLIMIT_NOFILE, &usual), 0);
        s_errorForFiles = 0;
        QCOMPARE(id.has_value(), isOk);
        // The library of Wayland still sends files through the function of this test, and sends this one later.
        QCOMPARE(s_refusedSends > 0, isOk);
        if (isOk) {
            QTRY_COMPARE(finished.count(), 2);
            QCOMPARE(finished.at(1), QVariantList({*id, true, QByteArray("words")}));
            return;
        }
        QVERIFY(!id.error().isEmpty());
        QCOMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        QCOMPARE(openFiles(), before);
        // The connection still works.
        const std::expected<quint64, QString> later = m_device->read(Plain, 100);
        QVERIFY(later);
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(finished.at(1), QVariantList({*later, true, QByteArray("words")}));
    }

    void aCanceledRead()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        quint64 first = 0;
        quint64 second = 0;
        const int canceled = handOverRead(first);
        const int other = handOverRead(second);
        QVERIFY(canceled >= 0 && other >= 0);
        QVERIFY(!isUnread(canceled, 0));
        m_device->cancelRead(first);
        m_device->cancelRead(first);
        QVERIFY(isUnread(canceled));
        ::close(canceled);
        QVERIFY(!isUnread(other, 0));
        answer(other, "other");
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0), QVariantList({second, true, QByteArray("other")}));
        settle();
        QCOMPARE(finished.count(), 1);
    }

    /// The content is there, but the signal is not.
    void aReadCanceledBeforeItsSignal()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        quint64 id = 0;
        const int fd = handOverRead(id);
        QVERIFY(fd >= 0);
        const int files = openFiles();
        answer(fd, "words");
        // No event loop runs here. The thread closes its end when it has all.
        const QDeadlineTimer limit(std::chrono::seconds(20));
        while (openFiles() > files - 2 && !limit.hasExpired()) {
            std::this_thread::yield();
        }
        QCOMPARE(openFiles(), files - 2);
        m_device->cancelRead(id);
        const std::expected<quint64, QString> next = m_device->read(Plain, 100);
        QVERIFY(next);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0), QVariantList({*next, true, QByteArray("words")}));
        settle();
        QCOMPARE(finished.count(), 1);
    }

    void aSlotCancelsTheOtherRead()
    {
        QList<quint64> ended;
        std::array<quint64, 2> ids{};
        std::array<int, 2> fds{};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            fds[i] = handOverRead(ids[i]);
            QVERIFY(fds[i] >= 0);
        }
        connect(m_device.get(), &ClipboardDevice::readFinished, this, [&](quint64 id) {
            ended.append(id);
            m_device->cancelRead(ids[0]);
            m_device->cancelRead(ids[1]);
        });
        for (const int fd : fds) {
            answer(fd, "words");
        }
        QTRY_VERIFY(!ended.isEmpty());
        settle();
        QCOMPARE(ended.size(), 1);
    }

    /// The type is the same, and the new content comes first. Only the id tells which one it is.
    void twoContentsOfOneType()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        quint64 before = 0;
        const int old = handOverRead(before);
        QVERIFY(old >= 0);
        s_server->copyFromAnotherClient({{Plain, "new"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Plain));
        const std::expected<quint64, QString> after = m_device->read(Plain, 100);
        QVERIFY(after);
        QTRY_COMPARE(finished.count(), 1);
        answer(old, "old");
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(finished.at(0), QVariantList({*after, true, QByteArray("new")}));
        QCOMPARE(finished.at(1), QVariantList({before, true, QByteArray("old")}));
    }

    /// Another program starts an answer and never ends it.
    void aSourceThatNeverEnds()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        quint64 id = 0;
        const int stuck = handOverRead(id);
        QVERIFY(stuck >= 0);
        QCOMPARE(::write(stuck, "begin", 5), ssize_t(5));
        s_server->copyFromAnotherClient({{Plain, "new"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Plain));
        const std::expected<quint64, QString> next = m_device->read(Plain, 100);
        QVERIFY(next);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0), QVariantList({*next, true, QByteArray("new")}));
        m_device->cancelRead(id);
        QVERIFY(isUnread(stuck));
        ::close(stuck);
        settle();
        QCOMPARE(finished.count(), 1);
    }

    /// The events are there before the read starts, but a signal in read() would have an id that the caller does not
    /// know yet.
    void noSignalBeforeTheId()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QSignalSpy changed(m_device.get(), &ClipboardDevice::selectionChanged);
        s_server->finishDevices();
        queueEvents();
        quint64 id = 0;
        const int fd = handOverRead(id);
        QCOMPARE(finished.count(), 0);
        QCOMPARE(changed.count(), 0);
        QVERIFY(id != 0);
        QVERIFY(fd >= 0);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0), QVariantList({id, false, QByteArray()}));
        ::close(fd);
    }

    void eachReadEndsWithTheSeat()
    {
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        quint64 id = 0;
        const int read = handOverRead(id);
        const int other = handOver([this] {
            m_device->receive(Plain);
        });
        QVERIFY(read >= 0 && other >= 0);
        s_server->finishDevices();
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0), QVariantList({id, false, QByteArray()}));
        QCOMPARE(received.count(), 1);
        QCOMPARE(received.at(0), QVariantList({Plain, QByteArray()}));
        QVERIFY(!m_device->read(Plain, 100));
        settle();
        QCOMPARE(finished.count(), 1);
        for (const int fd : {read, other}) {
            QVERIFY(isUnread(fd));
            ::close(fd);
        }
    }

    /// A slot of the last signals can still cancel a read.
    void aReadCanceledWithTheSeat()
    {
        std::array<quint64, 3> ids{};
        std::array<int, 3> fds{};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            fds[i] = handOverRead(ids[i]);
            QVERIFY(fds[i] >= 0);
        }
        QList<quint64> ended;
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this, [&] {
            m_device->cancelRead(ids[0]);
        });
        connect(m_device.get(), &ClipboardDevice::readFinished, this, [&](quint64 id) {
            ended.append(id);
            m_device->cancelRead(ids[2]);
        });
        s_server->finishDevices();
        QTRY_VERIFY(!ended.isEmpty());
        settle();
        QCOMPARE(ended, QList<quint64>{ids[1]});
        for (const int fd : fds) {
            ::close(fd);
        }
    }

    void theOwnSelection()
    {
        QVERIFY(!m_device->ownsSelection());
        m_device->setSelection({{List, "file:///b"}});
        QVERIFY(m_device->ownsSelection());
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QVERIFY(m_device->read(List, 100));
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(2).toByteArray(), QByteArray("file:///b"));
        s_server->copyFromAnotherClient({{Plain, "new"}});
        QTRY_VERIFY(!m_device->ownsSelection());
        m_device->setSelection({{List, "file:///c"}});
        QVERIFY(m_device->ownsSelection());
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        s_server->finishDevices();
        QTRY_VERIFY(!m_device->ownsSelection());
    }

    void aSecondOwnSelectionLeavesNoGap()
    {
        m_device->setSelection({{List, "file:///b"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        QList<QStringList> changes;
        connect(m_device.get(), &ClipboardDevice::selectionChanged, this, [&changes](const QStringList& types) {
            changes.append(types);
        });
        m_device->setSelection({{Plain, "c"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Plain));
        settle();
        QCOMPARE(changes, QList<QStringList>{QStringList(Plain)});
        QVERIFY(m_device->ownsSelection());
        QCOMPARE(s_server->clipboard(), QStringList(Plain));
        QSignalSpy finished(m_device.get(), &ClipboardDevice::readFinished);
        QVERIFY(m_device->read(Plain, 100));
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(2).toByteArray(), QByteArray("c"));
    }

    void clearTakesTheOwnSelectionAway()
    {
        m_device->setSelection({{List, "file:///b"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        m_device->clearSelection();
        QVERIFY(!m_device->ownsSelection());
        QTRY_COMPARE(m_device->mimeTypes(), QStringList());
        QCOMPARE(s_server->clipboard(), std::nullopt);
    }

    void clearKeepsTheSelectionOfAnotherClient()
    {
        m_device->clearSelection();
        settle();
        QCOMPARE(s_server->clipboard(), QStringList({Plain, List}));
        m_device->setSelection({{List, "file:///b"}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(List));
        // The device does not know yet that another client was faster.
        s_server->copyFromAnotherClient({{Plain, "new"}});
        QVERIFY(m_device->ownsSelection());
        m_device->clearSelection();
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Plain));
        settle();
        QCOMPARE(s_server->clipboard(), QStringList(Plain));
    }

    /// A program that does not expect a full pipe stops there, and its content comes cut.
    void aLargeContentOfASimpleProgram()
    {
        s_server->copyFromAnotherClient({{Png, QByteArray(Large, 'a')}});
        QTRY_COMPARE(m_device->mimeTypes(), QStringList(Png));
        QSignalSpy received(m_device.get(), &ClipboardDevice::dataReceived);
        m_device->receive(Png);
        QTRY_COMPARE(received.count(), 1);
        QCOMPARE(received.at(0).at(1).toByteArray().size(), Large);
    }

    /// Nobody reads the primary selection, and still each offer of it belongs to the device.
    void thePrimarySelectionLeavesNoOffer()
    {
#ifdef TEST_WLR_DATA_CONTROL
        QSKIP("The library binds version 1 of wlr-data-control, which has no primary selection.");
#endif
        settle();
        const int before = s_server->offers();
        for (int i = 0; i < 5; ++i) {
            s_server->mark();
        }
        settle();
        QCOMPARE(s_server->offers(), before);
        QCOMPARE(m_device->mimeTypes(), QStringList({Plain, List}));
    }
};

int main(int argc, char** argv)
{
    ClipboardServer server;
    const int fd = server.start();
    if (fd < 0) {
        return 1;
    }
    s_server = &server;
    qputenv("WAYLAND_SOCKET", QByteArray::number(fd));
    qputenv("QT_QPA_PLATFORM", "wayland");
#ifdef TEST_QT_DATA_CONTROL
    qputenv("QT_WAYLAND_USE_DATA_CONTROL", "1");
#endif
    // The plugin of this build, and not one of the system.
    qputenv("QT_WAYLAND_SHELL_INTEGRATION", "phosphorwayland");
    QCoreApplication::addLibraryPath(QFileInfo(QStringLiteral(PHOSPHORWAYLAND_QPA_PLUGIN)).path()
                                     + QStringLiteral("/.."));
    QGuiApplication app(argc, argv);
    TestClipboardDevice test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_clipboarddevice.moc"
