// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// ClipboardDevice with the real Wayland platform plugin of Qt against an in-process server. The server is the only
// clipboard here: no test reads or writes the one of the session. Qt waits for the server when it starts, so the server
// runs in a thread of its own.
//
// CMake builds this file two times: for ext-data-control, and with TEST_WLR_DATA_CONTROL for the older
// wlr-data-control. Both protocols have the same requests and events in the same order, so the server uses the types
// and the functions of ext for both, and only the names of the interfaces are different.

#include <PhosphorWayland/ClipboardDevice.h>

#include "ext-data-control-v1-server-protocol.h"
#include "ext-session-lock-v1-server-protocol.h"
#include "wlr-data-control-unstable-v1-server-protocol.h"

#include <QDeadlineTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

using PhosphorWayland::ClipboardDevice;

namespace {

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

    /// The offers that the clients still hold.
    int offers()
    {
        const std::scoped_lock lock(m_mutex);
        return m_offers;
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

} // namespace

class TestClipboardDevice : public QObject
{
    Q_OBJECT

private:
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
        for (int i = 0; i < 5; ++i) {
            s_server->mark();
        }
        settle();
        QCOMPARE(s_server->offers(), 1);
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
    // The plugin of this build, and not one of the system.
    qputenv("QT_WAYLAND_SHELL_INTEGRATION", "phosphorwayland");
    QCoreApplication::addLibraryPath(QFileInfo(QStringLiteral(PHOSPHORWAYLAND_QPA_PLUGIN)).path()
                                     + QStringLiteral("/.."));
    QGuiApplication app(argc, argv);
    TestClipboardDevice test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_clipboarddevice.moc"
