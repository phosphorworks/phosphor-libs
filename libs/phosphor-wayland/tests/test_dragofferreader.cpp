// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// DragOfferReader with the real Wayland platform plugin of Qt against an in-process server, which plays the program
// that drags. No test takes part in a drag of the session. Qt waits for the server when it starts, so the server runs
// in a thread of its own.
//
// CMake builds this file two times. With TEST_ANOTHER_QT it has the source of the class too, built as for another
// version of Qt.

#include <PhosphorWayland/DragOfferReader.h>
#include <PhosphorWayland/LayerSurface.h>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#endif
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-server-protocol.h"
#undef namespace
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <QDeadlineTimer>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QWindow>
#include <QtWaylandClient/private/qwaylanddatadevice_p.h>
#include <QtWaylandClient/private/qwaylanddataoffer_p.h>
#include <QtWaylandClient/private/qwaylanddisplay_p.h>
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>
#include <QtWaylandClient/private/qwaylandintegration_p.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <atomic>
#include <csignal>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

using PhosphorWayland::DragOfferReader;
using PhosphorWayland::LayerSurface;
using End = DragOfferReader::End;

namespace DragTest {

using Contents = QMap<QString, QByteArray>;

/// The actions that the window allows, and the one that it prefers.
using Actions = std::pair<uint32_t, uint32_t>;

const QString Plain = QStringLiteral("text/plain");
const QString List = QStringLiteral("text/uri-list");
constexpr uint32_t Copy = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
constexpr uint32_t Move = WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
constexpr qint64 Limit = 1024 * 1024;

/// A write to a pipe that nobody reads gives an error in this thread, and does not end the program.
void blockPipeSignal()
{
    sigset_t pipe;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe, nullptr);
}

/// A compositor and the program that drags. A mutex guards all state: the server thread holds it while it dispatches,
/// and the test holds it in each call.
class DragServer
{
public:
    DragServer()
    {
        m_display = wl_display_create();
        wl_display_init_shm(m_display);
        wl_global_create(m_display, &wl_compositor_interface, 4, this, &bindCompositor);
        wl_global_create(m_display, &wl_output_interface, 2, this, &bindOutput);
        wl_global_create(m_display, &wl_seat_interface, 5, this, &bindSeat);
        wl_global_create(m_display, &wl_data_device_manager_interface, 3, this, &bindDataManager);
        wl_global_create(m_display, &zwlr_layer_shell_v1_interface, 4, this, &bindLayerShell);
    }

    DragServer(const DragServer&) = delete;
    DragServer& operator=(const DragServer&) = delete;

    ~DragServer()
    {
        m_stop = true;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        wl_display_destroy_clients(m_display);
        wl_display_destroy(m_display);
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

    /// Another program drags @p contents, and the pointer goes on the newest window. The program deletes the file
    /// @p moved when the drop is a move, as a file manager does it.
    void enter(const Contents& contents, uint32_t actions = Copy | Move, const QString& moved = {})
    {
        const std::scoped_lock lock(m_mutex);
        m_contents = contents;
        m_actions = actions;
        m_moved = moved;
        m_chosen = 0;
        m_isAccepted = false;
        m_isDropped = false;
        m_isFinished = false;
        m_answers.clear();
        static const struct wl_data_offer_interface kOffer = {
            .accept =
                [](wl_client*, wl_resource* resource, uint32_t, const char* type) {
                    of(resource)->m_isAccepted = type != nullptr;
                },
            .receive =
                [](wl_client*, wl_resource* resource, const char* type, int32_t fd) {
                    of(resource)->serve(QString::fromUtf8(type), fd);
                },
            .destroy = destroyResource,
            .finish =
                [](wl_client*, wl_resource* resource) {
                    of(resource)->finish();
                },
            .set_actions =
                [](wl_client*, wl_resource* resource, uint32_t allowed, uint32_t preferred) {
                    of(resource)->takeAnswer(resource, {allowed, preferred});
                },
        };
        wl_resource* const offer = wl_resource_create(wl_resource_get_client(m_device), &wl_data_offer_interface, 3, 0);
        wl_resource_set_implementation(offer, &kOffer, this, nullptr);
        wl_data_device_send_data_offer(m_device, offer);
        for (const QString& type : contents.keys()) {
            wl_data_offer_send_offer(offer, type.toUtf8().constData());
        }
        wl_data_offer_send_source_actions(offer, actions);
        wl_data_device_send_enter(m_device, wl_display_next_serial(m_display), m_windows.back(), at(), at(), offer);
        wl_display_flush_clients(m_display);
    }

    enum class Last {
        Motion,
        Drop,
        Leave
    };
    /// @p count motions, and then a drop or a leave when @p last says so. The window gets all of them at once.
    void motion(int count = 1, Last last = Last::Motion)
    {
        const std::scoped_lock lock(m_mutex);
        for (int i = 0; i < count; ++i) {
            wl_data_device_send_motion(m_device, ++m_time, at(), at());
        }
        if (last == Last::Drop) {
            m_isDropped = true;
            wl_data_device_send_drop(m_device);
        } else if (last == Last::Leave) {
            wl_data_device_send_leave(m_device);
        }
        wl_display_flush_clients(m_display);
    }

    /// The user holds Shift. This compositor then takes "move" when both sides allow it, and only without a key the
    /// action that the window prefers.
    void holdShift(bool isHeld)
    {
        const std::scoped_lock lock(m_mutex);
        m_hasShift = isHeld;
    }

    /// The action that the source of the drag knows now.
    uint32_t chosen()
    {
        const std::scoped_lock lock(m_mutex);
        return m_chosen;
    }

    /// The answers to the drag since the last call, in order.
    QList<Actions> takeAnswers()
    {
        const std::scoped_lock lock(m_mutex);
        return std::exchange(m_answers, {});
    }

    /// True when the window answered a drag after it finished it. The protocol does not allow that.
    bool hasLateAnswer()
    {
        const std::scoped_lock lock(m_mutex);
        return m_hasLateAnswer;
    }

    void leave()
    {
        const std::scoped_lock lock(m_mutex);
        wl_data_device_send_leave(m_device);
        wl_display_flush_clients(m_display);
    }

    /// The user lets the button go. A drag that the window did not accept leaves.
    void drop()
    {
        const std::scoped_lock lock(m_mutex);
        if (m_isAccepted && m_chosen != 0) {
            m_isDropped = true;
            wl_data_device_send_drop(m_device);
        } else {
            wl_data_device_send_leave(m_device);
        }
        wl_display_flush_clients(m_display);
    }

    /// The test itself answers the next reads. handedOver() gives its ends of the pipes.
    void handOverReads(bool isOn)
    {
        const std::scoped_lock lock(m_mutex);
        m_handsOver = isOn;
    }

    std::vector<int> handedOver()
    {
        const std::scoped_lock lock(m_mutex);
        return std::exchange(m_handedOver, {});
    }

    /// The types that the window asked for since the last call, in order.
    QStringList takeReceived()
    {
        const std::scoped_lock lock(m_mutex);
        return std::exchange(m_received, {});
    }

    /// The actions of the finished drops since the last call, in order.
    QList<uint32_t> takeFinished()
    {
        const std::scoped_lock lock(m_mutex);
        return std::exchange(m_finished, {});
    }

private:
    static DragServer* of(wl_resource* resource)
    {
        return static_cast<DragServer*>(wl_resource_get_user_data(resource));
    }

    static void destroyResource(wl_client*, wl_resource* resource)
    {
        wl_resource_destroy(resource);
    }

    static wl_fixed_t at()
    {
        return wl_fixed_from_int(10);
    }

    void serve(const QString& type, int fd)
    {
        m_received.append(type);
        if (m_handsOver) {
            m_handedOver.push_back(fd);
            return;
        }
        // As a simple program does it: it writes until a write fails.
        m_writers.emplace_back([fd, data = m_contents.value(type)] {
            blockPipeSignal();
            qsizetype written = 0;
            while (written < data.size()) {
                const ssize_t count = ::write(fd, data.constData() + written, size_t(data.size() - written));
                if (count <= 0) {
                    break;
                }
                written += count;
            }
            ::close(fd);
        });
    }

    /// Shift first, then the action that the window prefers, then another one that both allow. The drop fixes it.
    void takeAnswer(wl_resource* offer, Actions answer)
    {
        m_answers.append(answer);
        m_hasLateAnswer |= m_isFinished;
        if (m_isDropped) {
            return;
        }
        const auto [allowed, preferred] = answer;
        const uint32_t both = allowed & m_actions;
        m_chosen = (m_hasShift && (both & Move)) ? Move
            : (both & preferred)                 ? preferred
            : (both & Copy)                      ? Copy
                                                 : (both & Move);
        wl_data_offer_send_action(offer, m_chosen);
    }

    void finish()
    {
        m_isFinished = true;
        m_finished.append(m_chosen);
        if (m_chosen == Move && !m_moved.isEmpty()) {
            QFile::remove(m_moved);
        }
    }

    static void bindOutput(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        wl_resource* const output = wl_resource_create(client, &wl_output_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(output, nullptr, nullptr, nullptr);
        wl_output_send_geometry(output, 0, 0, 520, 290, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Test", "Test",
                                WL_OUTPUT_TRANSFORM_NORMAL);
        wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT, 1920, 1080, 60000);
        wl_output_send_scale(output, 1);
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
        wl_seat_send_name(seat, "test");
    }

    static void bindDataManager(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct wl_data_source_interface kSource = {
            .offer = [](wl_client*, wl_resource*, const char*) { },
            .destroy = destroyResource,
            .set_actions = [](wl_client*, wl_resource*, uint32_t) { },
        };
        static const struct wl_data_device_interface kDevice = {
            .start_drag = [](wl_client*, wl_resource*, wl_resource*, wl_resource*, wl_resource*, uint32_t) { },
            .set_selection = [](wl_client*, wl_resource*, wl_resource*, uint32_t) { },
            .release = destroyResource,
        };
        // Newer versions of the library have a request more.
        static const struct wl_data_device_manager_interface kManager = []() {
            struct wl_data_device_manager_interface i{};
            i.create_data_source = [](wl_client* c, wl_resource*, uint32_t sourceId) {
                wl_resource* const source = wl_resource_create(c, &wl_data_source_interface, 3, sourceId);
                wl_resource_set_implementation(source, &kSource, nullptr, nullptr);
            };
            i.get_data_device = [](wl_client* c, wl_resource* resource, uint32_t deviceId, wl_resource*) {
                wl_resource* const device = wl_resource_create(c, &wl_data_device_interface, 3, deviceId);
                wl_resource_set_implementation(device, &kDevice, nullptr, nullptr);
                of(resource)->m_device = device;
            };
            return i;
        }();
        wl_resource* const manager =
            wl_resource_create(client, &wl_data_device_manager_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(manager, &kManager, data, nullptr);
    }

    static void bindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct wl_surface_interface kSurface = []() {
            struct wl_surface_interface i{};
            i.destroy = destroyResource;
            i.attach = [](wl_client*, wl_resource*, wl_resource*, int32_t, int32_t) { };
            i.damage = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { };
            i.frame = [](wl_client* c, wl_resource*, uint32_t callbackId) {
                wl_resource* const callback = wl_resource_create(c, &wl_callback_interface, 1, callbackId);
                wl_callback_send_done(callback, 0);
                wl_resource_destroy(callback);
            };
            i.set_opaque_region = [](wl_client*, wl_resource*, wl_resource*) { };
            i.set_input_region = [](wl_client*, wl_resource*, wl_resource*) { };
            i.commit = [](wl_client*, wl_resource*) { };
            i.set_buffer_transform = [](wl_client*, wl_resource*, int32_t) { };
            i.set_buffer_scale = [](wl_client*, wl_resource*, int32_t) { };
            i.damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { };
            i.offset = [](wl_client*, wl_resource*, int32_t, int32_t) { };
            return i;
        }();
        static const struct wl_region_interface kRegion = {
            .destroy = destroyResource,
            .add = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
            .subtract = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
        };
        static const struct wl_compositor_interface kCompositor = []() {
            struct wl_compositor_interface i{};
            i.create_surface = [](wl_client* c, wl_resource* compositor, uint32_t surfaceId) {
                wl_resource* const surface =
                    wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(compositor), surfaceId);
                wl_resource_set_implementation(surface, &kSurface, wl_resource_get_user_data(compositor),
                                               [](wl_resource* dying) {
                                                   std::erase(of(dying)->m_windows, dying);
                                               });
            };
            i.create_region = [](wl_client* c, wl_resource*, uint32_t regionId) {
                wl_resource* const region = wl_resource_create(c, &wl_region_interface, 1, regionId);
                wl_resource_set_implementation(region, &kRegion, nullptr, nullptr);
            };
            return i;
        }();
        wl_resource* const resource =
            wl_resource_create(client, &wl_compositor_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kCompositor, data, nullptr);
    }

    static void bindLayerShell(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct zwlr_layer_surface_v1_interface kLayerSurface = {
            .set_size = [](wl_client*, wl_resource*, uint32_t, uint32_t) { },
            .set_anchor = [](wl_client*, wl_resource*, uint32_t) { },
            .set_exclusive_zone = [](wl_client*, wl_resource*, int32_t) { },
            .set_margin = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
            .set_keyboard_interactivity = [](wl_client*, wl_resource*, uint32_t) { },
            .get_popup = [](wl_client*, wl_resource*, wl_resource*) { },
            .ack_configure = [](wl_client*, wl_resource*, uint32_t) { },
            .destroy = destroyResource,
            .set_layer = [](wl_client*, wl_resource*, uint32_t) { },
            .set_exclusive_edge = [](wl_client*, wl_resource*, uint32_t) { },
        };
        static const struct zwlr_layer_shell_v1_interface kShell = {
            .get_layer_surface =
                [](wl_client* c, wl_resource* shell, uint32_t layerId, wl_resource* surface, wl_resource*, uint32_t,
                   const char*) {
                    of(shell)->m_windows.push_back(surface);
                    wl_resource* const layer = wl_resource_create(c, &zwlr_layer_surface_v1_interface,
                                                                  wl_resource_get_version(shell), layerId);
                    wl_resource_set_implementation(layer, &kLayerSurface, nullptr, nullptr);
                    zwlr_layer_surface_v1_send_configure(layer, 1, 200, 200);
                },
            .destroy = destroyResource,
        };
        wl_resource* const resource =
            wl_resource_create(client, &zwlr_layer_shell_v1_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kShell, data, nullptr);
    }

    std::mutex m_mutex;
    std::atomic<bool> m_stop = false;
    std::thread m_thread;
    std::vector<std::thread> m_writers;
    wl_display* m_display = nullptr;
    wl_resource* m_device = nullptr;
    std::vector<wl_resource*> m_windows;
    uint32_t m_time = 0;

    Contents m_contents;
    uint32_t m_actions = 0;
    QString m_moved;
    uint32_t m_chosen = 0;
    bool m_isAccepted = false;
    bool m_hasShift = false;
    bool m_isDropped = false;
    bool m_isFinished = false;
    bool m_hasLateAnswer = false;
    QList<Actions> m_answers;

    bool m_handsOver = false;
    std::vector<int> m_handedOver;
    QStringList m_received;
    QList<uint32_t> m_finished;
};

DragServer* s_server = nullptr;

#ifndef TEST_ANOTHER_QT
/// The member where Qt keeps the offer of the drag, named as in the class under test.
struct OfferTag
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    using Pointer = std::unique_ptr<QtWaylandClient::QWaylandDataOffer>;
#else
    using Pointer = QScopedPointer<QtWaylandClient::QWaylandDataOffer>;
#endif
    using Member = Pointer QtWaylandClient::QWaylandDataDevice::*;
    friend Member offerMember(OfferTag);
};

template<OfferTag::Member member>
struct OfferMember
{
    friend OfferTag::Member offerMember(OfferTag)
    {
        return member;
    }
};
template struct OfferMember<&QtWaylandClient::QWaylandDataDevice::m_dragOffer>;

OfferTag::Pointer& offerOfQt()
{
    auto* const display = QtWaylandClient::QWaylandIntegration::instance()->display();
    return display->inputDevices().constFirst()->dataDevice()->*offerMember(OfferTag{});
}

/// QScopedPointer, which Qt before 6.12 uses, has no way to take the offer that is not deprecated.
QT_WARNING_PUSH
QT_WARNING_DISABLE_DEPRECATED
void swapOffers(OfferTag::Pointer& one, OfferTag::Pointer& other)
{
    one.swap(other);
}
QT_WARNING_POP
#endif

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

qsizetype openFiles()
{
    return QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot).size();
}

/// True when nobody can read what this end writes.
bool isBroken(int fd)
{
    pollfd end{.fd = fd, .events = POLLOUT, .revents = 0};
    return ::poll(&end, 1, 0) == 1 && (end.revents & POLLERR);
}

struct Answer
{
    quint64 id = 0;
    End end = End::Failed;
    QByteArray data;
    friend bool operator==(const Answer&, const Answer&) = default;
};

/// A window that takes each drag as a copy, and reads its list when it comes.
class Target : public QWindow
{
public:
    Target()
    {
        LayerSurface::get(this);
        resize(200, 200);
        reader = std::make_unique<DragOfferReader>(this);
        QObject::connect(reader.get(), &DragOfferReader::readFinished, reader.get(),
                         [this](quint64 id, End end, const QByteArray& data) {
                             answers.append({id, end, data});
                             if (onAnswer) {
                                 onAnswer();
                             }
                         });
        show();
        settle();
    }

    std::expected<quint64, QString> read(const QDropEvent& event)
    {
        return reader->read(event, List, limit);
    }

    qint64 limit = Limit;
    bool refuses = false; ///< Accepts no drag that gives no read.
    std::function<void(const QDropEvent&)> onEnter; ///< In place of the read.
    std::function<void()> onAnswer;
    std::function<void(QDropEvent&)> onAccepted; ///< In each event of a drag that the window accepts.
    std::unique_ptr<DragOfferReader> reader;
    std::expected<quint64, QString> started = std::unexpected(QStringLiteral("no enter"));
    QList<Answer> answers;
    int drops = 0;
    bool isRead = false; ///< The last event belongs to the drag of the last read.

protected:
    bool event(QEvent* event) override
    {
        switch (event->type()) {
        case QEvent::DragEnter:
        case QEvent::DragMove:
        case QEvent::Drop: {
            auto* const drag = static_cast<QDropEvent*>(event);
            if (event->type() == QEvent::DragEnter) {
                if (onEnter) {
                    onEnter(*drag);
                } else {
                    started = read(*drag);
                }
            }
            isRead = reader && reader->isReadOf(started.value_or(0), *drag);
            drops += event->type() == QEvent::Drop ? 1 : 0;
            if (refuses && !started) {
                drag->ignore();
            } else {
                drag->setDropAction(Qt::CopyAction);
                drag->accept();
                if (onAccepted) {
                    onAccepted(*drag);
                }
            }
            return true;
        }
        default:
            return QWindow::event(event);
        }
    }
};

} // namespace DragTest

using namespace DragTest;

class TestDragOfferReader : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QWindow> m_modalWindow;

    /// The target answers "only copy" in each event, also in the drop.
    static void answerOnlyCopy(Target& target)
    {
        target.onAccepted = [&target](const QDropEvent& event) {
            target.reader->answerOnlyCopy(event);
        };
    }

    void openModalWindow()
    {
        m_modalWindow = std::make_unique<QWindow>();
        LayerSurface::get(m_modalWindow.get());
        m_modalWindow->setModality(Qt::ApplicationModal);
        m_modalWindow->resize(200, 200);
        m_modalWindow->show();
        settle();
    }

    /// The end of the pipe of the one read that the test answers. -1 when there is another number of them.
    static int oneRead()
    {
        const std::vector<int> ends = s_server->handedOver();
        return ends.size() == 1 ? ends.front() : -1;
    }

private Q_SLOTS:
    void initTestCase()
    {
        blockPipeSignal();
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("wayland"));
        QTRY_VERIFY(LayerSurface::isSupported());
    }

    void cleanup()
    {
        m_modalWindow.reset();
        s_server->handOverReads(false);
        s_server->holdShift(false);
        for (const int end : s_server->handedOver()) {
            ::close(end);
        }
        s_server->leave();
        settle();
        s_server->takeReceived();
        s_server->takeFinished();
        QVERIFY(!s_server->hasLateAnswer());
    }

#ifdef TEST_ANOTHER_QT
    /// The private member can have another place there, so nothing touches it. One line in the log, and not one for
    /// each drag.
    void anotherVersionOfQt()
    {
        static QStringList warnings;
        const QtMessageHandler before =
            qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&, const QString& text) {
                if (type == QtWarningMsg) {
                    warnings.append(text);
                }
            });
        const bool isSupported = DragOfferReader::isSupported();
        const qsizetype first = warnings.size();
        Target target;
        target.refuses = true;
        target.onEnter = [&](const QDropEvent& event) {
            target.started = target.read(event);
            target.reader->answerOnlyCopy(event);
        };
        for (int i = 0; i < 3; ++i) {
            s_server->enter({{List, "file:///a\r\n"}});
            settle();
            QCOMPARE(s_server->takeAnswers(), QList<Actions>());
            s_server->drop();
            settle();
        }
        qInstallMessageHandler(before);
        QVERIFY(!isSupported);
        QCOMPARE(first, 1);
        QVERIFY2(warnings.first().contains(QStringLiteral("6.0.1"))
                     && warnings.first().contains(QString::fromLatin1(qVersion())),
                 qPrintable(warnings.first()));
        QCOMPARE(warnings.size(), 1);
        QVERIFY(!target.started);
        QVERIFY(!target.started.error().isEmpty());
        QCOMPARE(target.drops, 0);
        QCOMPARE(target.answers, QList<Answer>());
        QCOMPARE(s_server->takeReceived(), QStringList());
    }
#else
    void theListComesBeforeTheDrop()
    {
        QVERIFY(DragOfferReader::isSupported());
        Target target;
        s_server->enter({{List, "file:///a\r\nfile:///b\r\n"}, {Plain, "words"}});
        settle();
        QVERIFY2(target.started, qPrintable(target.started.error_or(QString())));
        QVERIFY(*target.started != 0);
        QTRY_COMPARE(target.answers, QList<Answer>({{*target.started, End::Complete, "file:///a\r\nfile:///b\r\n"}}));
        // Qt still has the drag.
        s_server->motion();
        s_server->drop();
        settle();
        QCOMPARE(target.drops, 1);
        QCOMPARE(s_server->takeFinished(), QList<uint32_t>({Copy}));
        QCOMPARE(target.answers.size(), 1);
        // One request for each read, and none for the drop.
        QCOMPARE(s_server->takeReceived(), QStringList({List}));
    }

    /// Much more than a pipe holds.
    void aLargeList()
    {
        Target target;
        const QByteArray list = QByteArray("file:///a\r\n").repeated(50000);
        s_server->enter({{List, list}});
        QTRY_COMPARE(target.answers.size(), 1);
        QCOMPARE(target.answers.first().end, End::Complete);
        QCOMPARE(target.answers.first().data, list);
    }

    void aListAboveTheLimit()
    {
        Target target;
        target.limit = 10;
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        QVERIFY(target.started);
        QTRY_COMPARE(target.answers, QList<Answer>({{*target.started, End::TooLarge, {}}}));
        s_server->leave();
        target.limit = 11;
        s_server->enter({{List, "file:///a\r\n"}});
        QTRY_COMPARE(target.answers.size(), 2);
        QCOMPARE(target.answers.last().end, End::Complete);
    }

    /// The program does not wait for a source that gives nothing.
    void aSourceThatWaits()
    {
        Target target;
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        const int end = oneRead();
        QVERIFY(end >= 0);
        QCOMPARE(::write(end, "file:", 5), 5);
        for (int i = 0; i < 5; ++i) {
            s_server->motion();
            settle();
        }
        QCOMPARE(target.answers, QList<Answer>());
        QCOMPARE(::write(end, "///a\r\n", 6), 6);
        ::close(end);
        QTRY_COMPARE(target.answers, QList<Answer>({{*target.started, End::Complete, "file:///a\r\n"}}));
    }

    void theEndOfTheDragEndsTheRead_data()
    {
        QTest::addColumn<QString>("what");
        for (const char* const what : {"leave", "drop", "hide", "modal window", "reconnect", "cancel"}) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void theEndOfTheDragEndsTheRead()
    {
        QFETCH(const QString, what);
        Target target;
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        const int end = oneRead();
        QVERIFY(end >= 0);
        QVERIFY(!isBroken(end));
        QCOMPARE(target.answers, QList<Answer>());
        if (what == QLatin1String("leave")) {
            s_server->leave();
        } else if (what == QLatin1String("drop")) {
            s_server->drop();
        } else if (what == QLatin1String("hide")) {
            target.hide();
        } else if (what == QLatin1String("modal window")) {
            openModalWindow();
        } else if (what == QLatin1String("reconnect")) {
            Q_EMIT QtWaylandClient::QWaylandIntegration::instance()->display()->connected();
        } else {
            target.reader->cancel();
            QCOMPARE(target.answers.size(), 1);
        }
        QTRY_COMPARE(target.answers, QList<Answer>({{*target.started, End::Canceled, {}}}));
        QTRY_VERIFY(isBroken(end));
        ::close(end);
        m_modalWindow.reset();
        settle();
        target.reader->cancel();
        QCOMPARE(target.answers.size(), 1);
        QCOMPARE(target.drops, what == QLatin1String("drop") ? 1 : 0);
    }

    /// Qt gives no leave for the first drag here, and no enter for the second one.
    void anotherDragAfterAModalWindow()
    {
        Target target;
        s_server->enter({{List, "file:///a\r\n"}});
        QTRY_COMPARE(target.answers.size(), 1);
        const quint64 first = target.started.value_or(0);
        target.isRead = false;
        s_server->motion();
        settle();
        QVERIFY(target.isRead);
        openModalWindow();
        s_server->leave();
        settle();
        m_modalWindow.reset();
        settle();
        s_server->enter({{List, "file:///b\r\n"}});
        settle();
        s_server->motion();
        settle();
        // With an enter, the second drag has a read of its own. Without one, nothing takes the old list for it.
        QCOMPARE(target.isRead, target.started.value_or(0) != first);
    }

    /// Qt shows both types under another name.
    void theTypesHaveTheNamesOfTheSource()
    {
        const QString utf8 = QStringLiteral("text/plain;charset=utf-8");
        Target target;
        QStringList refused;
        bool isShownByQt = false;
        target.onEnter = [&](const QDropEvent& event) {
            isShownByQt = event.mimeData()->hasFormat(List) && event.mimeData()->hasFormat(Plain);
            for (const QString& type : {List, Plain}) {
                refused.append(target.reader->read(event, type, Limit).error_or(QStringLiteral("a read")));
            }
            target.started = target.reader->read(event, utf8, Limit);
        };
        s_server->enter({{QStringLiteral("text/x-moz-url"), "x"}, {utf8, "words"}});
        QTRY_COMPARE(target.answers.size(), 1);
        QVERIFY(isShownByQt);
        QCOMPARE(target.answers.first(), (Answer{*target.started, End::Complete, "words"}));
        QCOMPARE(refused,
                 QStringList({QStringLiteral("The drag has no text/uri-list."),
                              QStringLiteral("The drag has no text/plain.")}));
        QCOMPARE(s_server->takeReceived(), QStringList({utf8}));
    }

    void theWindowGoesAway()
    {
        QList<Answer> answers;
        std::unique_ptr<DragOfferReader> reader;
        auto window = std::make_unique<QWindow>();
        LayerSurface::get(window.get());
        window->resize(200, 200);
        window->show();
        settle();
        reader = std::make_unique<DragOfferReader>(window.get());
        connect(reader.get(), &DragOfferReader::readFinished, this,
                [&answers](quint64 id, End end, const QByteArray& data) {
                    answers.append({id, end, data});
                });
        // The window accepts no drag, and the read starts as for the first move.
        s_server->handOverReads(true);
        std::expected<quint64, QString> started = std::unexpected(QString());
        struct Filter : QObject
        {
            std::function<void(const QDropEvent&)> onEnter;
            bool eventFilter(QObject*, QEvent* event) override
            {
                if (event->type() == QEvent::DragEnter) {
                    onEnter(*static_cast<QDropEvent*>(event));
                }
                return false;
            }
        } filter;
        filter.onEnter = [&](const QDropEvent& event) {
            started = reader->read(event, List, Limit);
        };
        window->installEventFilter(&filter);
        s_server->enter({{List, {}}});
        settle();
        QVERIFY(started);
        const int end = oneRead();
        QVERIFY(end >= 0);
        window.reset();
        QCOMPARE(answers, QList<Answer>({{*started, End::Canceled, {}}}));
        QTRY_VERIFY(isBroken(end));
        ::close(end);
        settle();
        QCOMPARE(answers.size(), 1);
    }

    /// A second drag comes while the source of the first one still waits.
    void theNextDrag()
    {
        Target target;
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        const std::expected<quint64, QString> first = target.started;
        const int end = oneRead();
        QVERIFY(first && end >= 0);
        s_server->handOverReads(false);
        s_server->leave();
        s_server->enter({{List, "file:///b\r\n"}});
        QTRY_COMPARE(target.answers.size(), 2);
        QVERIFY(target.started && *target.started != *first);
        QCOMPARE(target.answers,
                 QList<Answer>({{*first, End::Canceled, {}}, {*target.started, End::Complete, "file:///b\r\n"}}));
        // What the first source writes now goes to nobody.
        QTRY_VERIFY(isBroken(end));
        ::close(end);
        settle();
        QCOMPARE(target.answers.size(), 2);
    }

    /// Two reads of one drag. The first one gets its answer only after read() returned.
    void aReadEndsTheOneBefore()
    {
        Target target;
        QList<quint64> ids;
        qsizetype answersInTheRead = -1;
        bool isOnlyTheLast = false;
        target.onEnter = [&](const QDropEvent& event) {
            ids.append(target.read(event).value_or(0));
            ids.append(target.read(event).value_or(0));
            answersInTheRead = target.answers.size();
            isOnlyTheLast = target.reader->isReadOf(ids.at(1), event) && !target.reader->isReadOf(ids.at(0), event);
        };
        s_server->enter({{List, "file:///a\r\n"}});
        QTRY_COMPARE(target.answers.size(), 2);
        settle();
        QCOMPARE(answersInTheRead, 0);
        QVERIFY(isOnlyTheLast);
        QVERIFY(ids.at(0) != 0 && ids.at(1) != 0 && ids.at(0) != ids.at(1));
        QCOMPARE(target.answers.size(), 2);
        QVERIFY(target.answers.contains({ids.at(0), End::Canceled, {}}));
        QVERIFY(target.answers.contains({ids.at(1), End::Complete, "file:///a\r\n"}));
    }

    /// The thread is done, but the program did not take the result yet.
    void cancelWithAResultThatWaits()
    {
        Target target;
        target.limit = 4;
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        const int end = oneRead();
        QVERIFY(end >= 0);
        QCOMPARE(::write(end, "file:///a\r\n", 11), 11);
        // The thread closes its end when the list is too large. No event of the program runs until then.
        const QDeadlineTimer limit(20000);
        while (!isBroken(end) && !limit.hasExpired()) {
            std::this_thread::yield();
        }
        QVERIFY(isBroken(end));
        ::close(end);
        target.reader->cancel();
        QCOMPARE(target.answers, QList<Answer>({{*target.started, End::Canceled, {}}}));
        settle();
        QCOMPARE(target.answers.size(), 1);
        // The old result does not take the place of the next one.
        s_server->handOverReads(false);
        s_server->leave();
        target.limit = Limit;
        s_server->enter({{List, "file:///b\r\n"}});
        QTRY_COMPARE(target.answers.size(), 2);
        QCOMPARE(target.answers.last(), (Answer{*target.started, End::Complete, "file:///b\r\n"}));
    }

    void aSlotDeletesTheReader_data()
    {
        QTest::addColumn<bool>("cancel");
        QTest::newRow("the answer") << false;
        QTest::newRow("the leave") << true;
    }

    void aSlotDeletesTheReader()
    {
        QFETCH(const bool, cancel);
        Target target;
        target.onAnswer = [&] {
            target.reader.reset();
        };
        s_server->handOverReads(cancel);
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        QVERIFY(target.started);
        if (cancel) {
            s_server->leave();
        }
        QTRY_VERIFY(!target.reader);
        settle();
        QCOMPARE(target.answers.size(), 1);
    }

    void theReaderGoesAwayDuringTheRead()
    {
        Target target;
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        const int end = oneRead();
        QVERIFY(end >= 0);
        target.reader.reset();
        QVERIFY(isBroken(end));
        ::close(end);
        s_server->leave();
        settle();
        QCOMPARE(target.answers, QList<Answer>());
    }

    /// The pipe tells nothing about a source that stops in the middle, but the last line does.
    void aSourceThatStopsInTheMiddle()
    {
        Target target;
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        const int end = oneRead();
        QVERIFY(end >= 0);
        QCOMPARE(::write(end, "file:///a\r\nfile:///b", 20), 20);
        ::close(end);
        QTRY_COMPARE(target.answers.size(), 1);
        QCOMPARE(target.answers.first().end, End::Complete);
        QVERIFY(!DragOfferReader::endsWithLineEnd(target.answers.first().data));
    }

    void theLastLine_data()
    {
        QTest::addColumn<QByteArray>("list");
        QTest::addColumn<bool>("ends");
        QTest::newRow("Qt and GTK") << QByteArray("file:///a\r\nfile:///b\r\n") << true;
        QTest::newRow("only a line feed") << QByteArray("file:///a\nfile:///b\n") << true;
        QTest::newRow("Chromium, or cut in the last line") << QByteArray("file:///a\r\nfile:///b") << false;
        QTest::newRow("cut in the line end") << QByteArray("file:///a\r\nfile:///b\r") << false;
        QTest::newRow("cut between two lines, which nobody can see") << QByteArray("file:///a\r\n") << true;
        QTest::newRow("nothing") << QByteArray() << false;
    }

    void theLastLine()
    {
        QFETCH(const QByteArray, list);
        QTEST(DragOfferReader::endsWithLineEnd(list), "ends");
    }

    /// A source that only moves deletes its file after the drop, also when the window took the drag as a copy.
    void aSourceThatOnlyMoves_data()
    {
        QTest::addColumn<bool>("refuses");
        QTest::newRow("the window asks the reader") << true;
        QTest::newRow("the window takes it as a copy") << false;
    }

    void aSourceThatOnlyMoves()
    {
        QFETCH(const bool, refuses);
        QTemporaryDir folder;
        QFile file(folder.filePath(QStringLiteral("a")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        Target target;
        target.refuses = refuses;
        s_server->enter({{List, QUrl::fromLocalFile(file.fileName()).toEncoded() + "\r\n"}}, Move, file.fileName());
        settle();
        QVERIFY(!target.started);
        QVERIFY2(target.started.error().contains(QStringLiteral("copy")), qPrintable(target.started.error()));
        QCOMPARE(s_server->takeReceived(), QStringList());
        s_server->motion();
        settle();
        s_server->drop();
        settle();
        QCOMPARE(target.drops, refuses ? 0 : 1);
        QCOMPARE(s_server->takeFinished(), refuses ? QList<uint32_t>() : QList<uint32_t>({Move}));
        QCOMPARE(QFile::exists(file.fileName()), refuses);
        QCOMPARE(target.answers, QList<Answer>());
    }

    /// The source deletes its file when it hears "move".
    void aCompositorThatLooksAtTheKeysFirst_data()
    {
        QTest::addColumn<bool>("onlyCopy");
        QTest::newRow("only the answer of Qt") << false;
        QTest::newRow("only a copy") << true;
    }

    void aCompositorThatLooksAtTheKeysFirst()
    {
        QFETCH(const bool, onlyCopy);
        QTemporaryDir folder;
        QFile file(folder.filePath(QStringLiteral("a")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        Target target;
        if (onlyCopy) {
            answerOnlyCopy(target);
        }
        const uint32_t heard = onlyCopy ? Copy : Move;
        s_server->holdShift(true);
        s_server->enter({{List, QUrl::fromLocalFile(file.fileName()).toEncoded() + "\r\n"}}, Copy | Move,
                        file.fileName());
        settle();
        QVERIFY(target.started);
        QCOMPARE(s_server->chosen(), heard);
        // Qt gives all actions again after each motion.
        for (int i = 0; i < 3; ++i) {
            s_server->takeAnswers();
            s_server->motion();
            settle();
            QCOMPARE(s_server->takeAnswers(),
                     onlyCopy ? QList<Actions>({{Copy | Move, Copy}, {Copy, Copy}})
                              : QList<Actions>({{Copy | Move, Copy}}));
            QCOMPARE(s_server->chosen(), heard);
        }
        s_server->drop();
        settle();
        QCOMPARE(target.drops, 1);
        QCOMPARE(s_server->takeFinished(), QList<uint32_t>({heard}));
        QCOMPARE(QFile::exists(file.fileName()), onlyCopy);
    }

    /// The drop comes with the motion, so it is there before any event of the reader. The answer to the motion must
    /// still be complete before Qt finishes the drag, and nothing may come after that.
    void aDropDirectlyAfterAMotion()
    {
        Target target;
        answerOnlyCopy(target);
        s_server->holdShift(true);
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        s_server->takeAnswers();
        s_server->motion(1, DragServer::Last::Drop);
        settle();
        QCOMPARE(target.drops, 1);
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{Copy | Move, Copy}, {Copy, Copy}}));
        QCOMPARE(s_server->takeFinished(), QList<uint32_t>({Copy}));
        QVERIFY(!s_server->hasLateAnswer());
    }

    /// Qt after 6.12.1 takes the offer out of its member before the window gets the drop.
    void aDropWhereQtHasNoOffer()
    {
        struct Taker : QObject
        {
            OfferTag::Pointer offer;
            bool eventFilter(QObject*, QEvent* event) override
            {
                if (event->type() == QEvent::Drop) {
                    swapOffers(offer, offerOfQt());
                }
                return false;
            }
        } taker;
        Target target;
        target.onAccepted = [&](const QDropEvent& event) {
            target.reader->answerOnlyCopy(event);
            if (event.type() == QEvent::Drop) {
                swapOffers(offerOfQt(), taker.offer);
            }
        };
        // The last filter is the first one that gets the event.
        target.installEventFilter(&taker);
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        s_server->takeAnswers();
        s_server->motion(1, DragServer::Last::Drop);
        settle();
        QCOMPARE(target.drops, 1);
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{Copy | Move, Copy}, {Copy, Copy}}));
        QCOMPARE(s_server->takeFinished(), QList<uint32_t>({Copy}));
        QVERIFY(!s_server->hasLateAnswer());
    }

    /// The offer is gone before the reader could answer.
    void aLeaveDirectlyAfterAMotion()
    {
        Target target;
        answerOnlyCopy(target);
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        s_server->takeAnswers();
        s_server->motion(1, DragServer::Last::Leave);
        settle();
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{Copy | Move, Copy}}));
        // The next drag has its own answers.
        s_server->enter({{List, "file:///b\r\n"}});
        settle();
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{Copy | Move, Copy}, {Copy, Copy}}));
    }

    /// Two motions come at once. The first one is over an item that copies, the second one over an item that moves.
    void anotherItemTakesTheDragAsAMove()
    {
        Target target;
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        s_server->takeAnswers();
        int motions = 0;
        target.onAccepted = [&](QDropEvent& event) {
            if (++motions == 1) {
                target.reader->answerOnlyCopy(event);
            } else {
                event.setDropAction(Qt::MoveAction);
            }
        };
        s_server->motion(2);
        settle();
        QCOMPARE(motions, 2);
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{Copy | Move, Copy}, {Copy | Move, Move}}));
        QCOMPARE(s_server->chosen(), Move);
        s_server->drop();
        settle();
        QCOMPARE(s_server->takeFinished(), QList<uint32_t>({Move}));
    }

    void onlyTheAnswerOfQt_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<uint32_t>("actions");
        QTest::newRow("a drag that nobody read") << QStringLiteral("no read") << (Copy | Move);
        QTest::newRow("a drag of this program") << QStringLiteral("own") << (Copy | Move);
        QTest::newRow("a source that allows only a copy") << QStringLiteral("read") << Copy;
    }

    void onlyTheAnswerOfQt()
    {
        QFETCH(const QString, what);
        QFETCH(const uint32_t, actions);
        Target target;
        QMimeData own;
        own.setUrls({QUrl(QStringLiteral("file:///a"))});
        if (what == QLatin1String("no read")) {
            target.onEnter = [](const QDropEvent&) { };
        }
        target.onAccepted = [&](const QDropEvent& event) {
            if (what == QLatin1String("own")) {
                target.reader->answerOnlyCopy(QDropEvent(QPointF(), Qt::CopyAction | Qt::MoveAction, &own,
                                                         Qt::LeftButton, Qt::NoModifier, QEvent::DragMove));
            } else {
                target.reader->answerOnlyCopy(event);
            }
        };
        s_server->enter({{List, "file:///a\r\n"}}, actions);
        settle();
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{actions, Copy}}));
        s_server->motion();
        settle();
        QCOMPARE(s_server->takeAnswers(), QList<Actions>({{actions, Copy}}));
        s_server->drop();
        settle();
        QCOMPARE(target.drops, 1);
        QCOMPARE(s_server->takeAnswers(), QList<Actions>());
    }

    void noRead()
    {
        Target target;
        QList<QString> reasons;
        const qsizetype files = openFiles();
        target.onEnter = [&](const QDropEvent& event) {
            const auto reason = [&](const std::expected<quint64, QString>& started) {
                reasons.append(started.error_or(QStringLiteral("a read")));
            };
            reason(target.reader->read(event, Plain, Limit));
            reason(target.reader->read(event, List, -1));
            // The content of a drag in this program comes from no offer, also while Qt has one.
            QMimeData own;
            own.setUrls({QUrl(QStringLiteral("file:///a"))});
            reason(target.read(
                QDropEvent(QPointF(), Qt::CopyAction, &own, Qt::LeftButton, Qt::NoModifier, QEvent::DragMove)));
            // Nothing ends a read that starts with the drop.
            reason(
                target.read(QDropEvent(QPointF(), Qt::CopyAction, event.mimeData(), Qt::LeftButton, Qt::NoModifier)));
        };
        s_server->enter({{List, "file:///a\r\n"}});
        settle();
        QCOMPARE(reasons,
                 QList<QString>({QStringLiteral("The drag has no text/plain."),
                                 QStringLiteral("The size limit of the read is below zero."),
                                 QStringLiteral("The drag comes from no other program."),
                                 QStringLiteral("The drag dropped already.")}));
        QCOMPARE(openFiles(), files);
        QCOMPARE(target.answers, QList<Answer>());
        QCOMPARE(s_server->takeReceived(), QStringList());
    }

    /// Without a place for the pipe there is a reason, and Qt keeps its connection.
    void noFileForTheRead_data()
    {
        QTest::addColumn<bool>("hasThread");
        QTest::newRow("no thread yet") << false;
        QTest::newRow("a thread from a read before") << true;
    }

    void noFileForTheRead()
    {
        QFETCH(const bool, hasThread);
        Target target;
        QList<QString> reasons;
        qsizetype files = 0;
        qsizetype filesAfter = 0;
        target.onEnter = [&](const QDropEvent& event) {
            if (hasThread) {
                target.started = target.read(event);
                target.reader->cancel();
                // The server must have its end first: without a place for it, the connection ends.
                const QDeadlineTimer deadline(20000);
                while (s_server->takeReceived().isEmpty() && !deadline.hasExpired()) {
                    std::this_thread::yield();
                }
            }
            files = openFiles();
            rlimit before{};
            ::getrlimit(RLIMIT_NOFILE, &before);
            rlimit none = before;
            none.rlim_cur = 0;
            ::setrlimit(RLIMIT_NOFILE, &none);
            const std::expected<quint64, QString> refused = target.read(event);
            ::setrlimit(RLIMIT_NOFILE, &before);
            reasons.append(refused.error_or(QStringLiteral("a read")));
            filesAfter = openFiles();
        };
        s_server->handOverReads(true);
        s_server->enter({{List, {}}});
        settle();
        s_server->handOverReads(false);
        QCOMPARE(reasons.size(), 1);
        QVERIFY2(reasons.first().contains(hasThread ? QStringLiteral("no pipe") : QStringLiteral("no thread")),
                 qPrintable(reasons.first()));
        // The thread can still have closed the pipe of the read before.
        QVERIFY(filesAfter <= files);
        QCOMPARE(target.answers.size(), hasThread ? 1 : 0);
        // The next drag works.
        s_server->leave();
        target.onEnter = {};
        target.answers.clear();
        s_server->enter({{List, "file:///b\r\n"}});
        QTRY_COMPARE(target.answers.size(), 1);
        QCOMPARE(target.answers.first().data, QByteArray("file:///b\r\n"));
    }
#endif
};

int main(int argc, char** argv)
{
    DragServer server;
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
    TestDragOfferReader test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_dragofferreader.moc"
