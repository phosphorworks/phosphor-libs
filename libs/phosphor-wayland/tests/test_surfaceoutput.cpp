// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The output that a lock surface or a layer surface requests, with the real Wayland platform plugin of Qt against an
// in-process server. Qt waits for the server when it starts, so the server runs in a thread of its own.

#include <PhosphorWayland/LayerShellPluginLoader.h>
#include <PhosphorWayland/LayerSurface.h>
#include <PhosphorWayland/LockSurface.h>
#include <PhosphorWayland/SessionLock.h>

#include "ext-session-lock-v1-server-protocol.h"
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

#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QRegularExpression>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <QWindow>

#include <poll.h>
#include <sys/socket.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

using PhosphorWayland::LayerSurface;
using PhosphorWayland::LockSurface;
using PhosphorWayland::SessionLock;

namespace {

constexpr int OutputWidth = 1920;
constexpr int OutputHeight = 1080;

/// An output of the server. The model is its name, because QScreen::model() gives it to the test.
struct Output
{
    QByteArray model;
    QPoint position;
    wl_global* global = nullptr;
    std::vector<wl_resource*> resources;
};

/// A compositor that writes down the output of each surface request. A mutex guards all state: the server thread holds
/// it while it dispatches, and the test holds it while it reads or changes the outputs.
class OutputServer
{
public:
    OutputServer()
    {
        m_display = wl_display_create();
        wl_display_init_shm(m_display);
        wl_global_create(m_display, &wl_compositor_interface, 4, this, &bindCompositor);
        wl_global_create(m_display, &ext_session_lock_manager_v1_interface, 1, this, &bindLockManager);
        wl_global_create(m_display, &zwlr_layer_shell_v1_interface, 4, this, &bindLayerShell);
        addOutputLocked("start", QPoint(0, 0));
    }

    OutputServer(const OutputServer&) = delete;
    OutputServer& operator=(const OutputServer&) = delete;

    ~OutputServer()
    {
        m_stop = true;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        wl_display_destroy_clients(m_display);
        wl_display_destroy(m_display);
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

    void addOutput(const QByteArray& model, QPoint position)
    {
        const std::scoped_lock lock(m_mutex);
        addOutputLocked(model, position);
        wl_display_flush_clients(m_display);
    }

    void moveOutput(const QByteArray& model, QPoint position)
    {
        const std::scoped_lock lock(m_mutex);
        for (const std::unique_ptr<Output>& output : m_outputs) {
            if (output->global && output->model == model) {
                output->position = position;
                for (wl_resource* const resource : output->resources) {
                    describe(*output, resource);
                }
            }
        }
        wl_display_flush_clients(m_display);
    }

    void removeOutput(const QByteArray& model)
    {
        const std::scoped_lock lock(m_mutex);
        for (const std::unique_ptr<Output>& output : m_outputs) {
            if (output->global && output->model == model) {
                wl_global_destroy(std::exchange(output->global, nullptr));
            }
        }
        wl_display_flush_clients(m_display);
    }

    void removeAllOutputs()
    {
        const std::scoped_lock lock(m_mutex);
        for (const std::unique_ptr<Output>& output : m_outputs) {
            if (output->global) {
                wl_global_destroy(std::exchange(output->global, nullptr));
            }
        }
        wl_display_flush_clients(m_display);
    }

    /// The output on which the server puts a layer surface that requests none.
    void setActiveOutput(const QByteArray& model)
    {
        const std::scoped_lock lock(m_mutex);
        m_active = model;
    }

    /// The outputs of the surface requests since the last call, in order.
    QByteArrayList takeRequests()
    {
        const std::scoped_lock lock(m_mutex);
        return std::exchange(m_requests, {});
    }

private:
    void addOutputLocked(const QByteArray& model, QPoint position)
    {
        auto output = std::make_unique<Output>();
        output->model = model;
        output->position = position;
        output->global = wl_global_create(m_display, &wl_output_interface, 2, output.get(), &bindOutput);
        m_outputs.push_back(std::move(output));
    }

    static void describe(const Output& output, wl_resource* resource)
    {
        wl_output_send_geometry(resource, output.position.x(), output.position.y(), 520, 290,
                                WL_OUTPUT_SUBPIXEL_UNKNOWN, "Test", output.model.constData(),
                                WL_OUTPUT_TRANSFORM_NORMAL);
        wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT, OutputWidth, OutputHeight, 60000);
        wl_output_send_scale(resource, 1);
        wl_output_send_done(resource);
    }

    static void bindOutput(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        auto* const output = static_cast<Output*>(data);
        wl_resource* const resource = wl_resource_create(client, &wl_output_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, nullptr, output, [](wl_resource* dying) {
            std::erase(static_cast<Output*>(wl_resource_get_user_data(dying))->resources, dying);
        });
        output->resources.push_back(resource);
        describe(*output, resource);
    }

    static void destroyResource(wl_client*, wl_resource* resource)
    {
        wl_resource_destroy(resource);
    }

    static void bindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct wl_compositor_interface kCompositor = []() {
            struct wl_compositor_interface i{};
            i.create_surface = [](wl_client* c, wl_resource* resource, uint32_t surfaceId) {
                static const struct wl_surface_interface kSurface = []() {
                    struct wl_surface_interface surfaceImpl{};
                    surfaceImpl.destroy = destroyResource;
                    surfaceImpl.attach = [](wl_client*, wl_resource* waiting, wl_resource* buffer, int32_t, int32_t) {
                        auto* const server = static_cast<OutputServer*>(wl_resource_get_user_data(waiting));
                        // A compositor puts a surface on an output with its first content.
                        if (buffer && server->m_waiting == waiting) {
                            server->m_waiting = nullptr;
                            server->forActiveOutput(waiting, &wl_surface_send_enter);
                        }
                    };
                    surfaceImpl.damage = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { };
                    surfaceImpl.frame = [](wl_client* fc, wl_resource*, uint32_t callbackId) {
                        wl_resource* const callback = wl_resource_create(fc, &wl_callback_interface, 1, callbackId);
                        wl_callback_send_done(callback, 0);
                        wl_resource_destroy(callback);
                    };
                    surfaceImpl.set_opaque_region = [](wl_client*, wl_resource*, wl_resource*) { };
                    surfaceImpl.set_input_region = [](wl_client*, wl_resource*, wl_resource*) { };
                    surfaceImpl.commit = [](wl_client*, wl_resource*) { };
                    surfaceImpl.set_buffer_transform = [](wl_client*, wl_resource*, int32_t) { };
                    surfaceImpl.set_buffer_scale = [](wl_client*, wl_resource*, int32_t) { };
                    surfaceImpl.damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { };
                    surfaceImpl.offset = [](wl_client*, wl_resource*, int32_t, int32_t) { };
                    return surfaceImpl;
                }();
                wl_resource* const surface =
                    wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(resource), surfaceId);
                wl_resource_set_implementation(surface, &kSurface, wl_resource_get_user_data(resource), nullptr);
            };
            i.create_region = [](wl_client* c, wl_resource*, uint32_t regionId) {
                static const struct wl_region_interface kRegion = {
                    .destroy = destroyResource,
                    .add = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
                    .subtract = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
                };
                wl_resource* const region = wl_resource_create(c, &wl_region_interface, 1, regionId);
                wl_resource_set_implementation(region, &kRegion, nullptr, nullptr);
            };
            return i;
        }();
        wl_resource* const resource =
            wl_resource_create(client, &wl_compositor_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kCompositor, data, nullptr);
    }

    void record(wl_resource* output)
    {
        m_requests.append(output ? static_cast<Output*>(wl_resource_get_user_data(output))->model
                                 : QByteArrayLiteral("none"));
    }

    /// Calls @p send for the output on which a surface without an output of its own is.
    void forActiveOutput(wl_resource* surface, void (*send)(wl_resource*, wl_resource*)) const
    {
        for (const std::unique_ptr<Output>& output : m_outputs) {
            if (output->global && output->model == m_active) {
                for (wl_resource* const resource : output->resources) {
                    send(surface, resource);
                }
            }
        }
    }

    static void bindLockManager(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct ext_session_lock_surface_v1_interface kLockSurface = {
            .destroy = destroyResource,
            .ack_configure = [](wl_client*, wl_resource*, uint32_t) { },
        };
        static const struct ext_session_lock_v1_interface kLock = {
            .destroy = destroyResource,
            .get_lock_surface =
                [](wl_client* c, wl_resource* lock, uint32_t surfaceId, wl_resource*, wl_resource* output) {
                    static_cast<OutputServer*>(wl_resource_get_user_data(lock))->record(output);
                    wl_resource* const surface =
                        wl_resource_create(c, &ext_session_lock_surface_v1_interface, 1, surfaceId);
                    wl_resource_set_implementation(surface, &kLockSurface, nullptr, nullptr);
                    ext_session_lock_surface_v1_send_configure(surface, 1, OutputWidth, OutputHeight);
                },
            .unlock_and_destroy = destroyResource,
        };
        static const struct ext_session_lock_manager_v1_interface kManager = {
            .destroy = destroyResource,
            .lock =
                [](wl_client* c, wl_resource* manager, uint32_t lockId) {
                    wl_resource* const lock = wl_resource_create(c, &ext_session_lock_v1_interface, 1, lockId);
                    wl_resource_set_implementation(lock, &kLock, wl_resource_get_user_data(manager), nullptr);
                    ext_session_lock_v1_send_locked(lock);
                },
        };
        wl_resource* const resource =
            wl_resource_create(client, &ext_session_lock_manager_v1_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kManager, data, nullptr);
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
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    // A surface that hides leaves its output.
                    if (auto* const wlSurface = static_cast<wl_resource*>(wl_resource_get_user_data(resource))) {
                        static_cast<OutputServer*>(wl_resource_get_user_data(wlSurface))
                            ->forActiveOutput(wlSurface, &wl_surface_send_leave);
                    }
                    wl_resource_destroy(resource);
                },
            .set_layer = [](wl_client*, wl_resource*, uint32_t) { },
            .set_exclusive_edge = [](wl_client*, wl_resource*, uint32_t) { },
        };
        static const struct zwlr_layer_shell_v1_interface kShell = {
            .get_layer_surface =
                [](wl_client* c, wl_resource* shell, uint32_t surfaceId, wl_resource* wlSurface, wl_resource* output,
                   uint32_t, const char*) {
                    auto* const server = static_cast<OutputServer*>(wl_resource_get_user_data(shell));
                    server->record(output);
                    wl_resource* const surface = wl_resource_create(c, &zwlr_layer_surface_v1_interface,
                                                                    wl_resource_get_version(shell), surfaceId);
                    wl_resource_set_implementation(surface, &kLayerSurface, output ? nullptr : wlSurface, nullptr);
                    zwlr_layer_surface_v1_send_configure(surface, 1, OutputWidth, OutputHeight);
                    server->m_waiting = output ? nullptr : wlSurface;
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
    wl_display* m_display = nullptr;
    std::vector<std::unique_ptr<Output>> m_outputs;
    QByteArrayList m_requests;
    QByteArray m_active;
    wl_resource* m_waiting = nullptr; ///< a layer surface without an output, before its first content
};

OutputServer* s_server = nullptr;

QScreen* screenOf(const QByteArray& model)
{
    const QList<QScreen*> screens = QGuiApplication::screens();
    const auto it = std::find_if(screens.cbegin(), screens.cend(), [&model](const QScreen* screen) {
        return screen->model() == QString::fromUtf8(model);
    });
    return it == screens.cend() ? nullptr : *it;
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

/// A window for @p screen that asks for no position, as a lock screen and a panel do.
template<typename Surface>
std::unique_ptr<QWindow> windowOn(QScreen* screen)
{
    auto window = std::make_unique<QWindow>();
    Surface::get(window.get())->setScreen(screen);
    window->resize(OutputWidth, OutputHeight);
    return window;
}

} // namespace

class TestSurfaceOutput : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<SessionLock> m_lock;

    void setOutputs(QPoint a, QPoint b)
    {
        const QList<QScreen*> screens = QGuiApplication::screens();
        const QList<QPointer<QScreen>> old(screens.cbegin(), screens.cend());
        s_server->removeAllOutputs();
        // The new outputs can have the same names and positions, so wait until the old ones are gone.
        QTRY_VERIFY(std::all_of(old.cbegin(), old.cend(), [](const QPointer<QScreen>& screen) {
            return screen.isNull();
        }));
        s_server->addOutput("A", a);
        s_server->addOutput("B", b);
        QTRY_VERIFY(QGuiApplication::screens().size() == 2 && screenOf("A") && screenOf("B"));
        QTRY_COMPARE(screenOf("B")->geometry().topLeft(), b);
        QCOMPARE(QGuiApplication::primaryScreen(), screenOf("A"));
        s_server->takeRequests();
    }

    void lockSession()
    {
        m_lock = std::make_unique<SessionLock>();
        m_lock->lock();
        QTRY_VERIFY(m_lock->isLocked());
    }

private Q_SLOTS:
    void initTestCase()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("wayland"));
        QTRY_VERIFY(SessionLock::isSupported());
    }

    void cleanup()
    {
        if (m_lock) {
            m_lock->unlockAndDestroy();
            m_lock.reset();
        }
    }

    void eachSurfaceRequestsItsScreen_data()
    {
        QTest::addColumn<bool>("lock");
        QTest::addColumn<QPoint>("a");
        QTest::addColumn<QPoint>("b");
        for (const bool lock : {true, false}) {
            const char* const kind = lock ? "lock" : "layer";
            QTest::addRow("%s, B is right of A", kind) << lock << QPoint(0, 0) << QPoint(OutputWidth, 0);
            QTest::addRow("%s, B is left of A", kind) << lock << QPoint(OutputWidth, 0) << QPoint(0, 0);
            QTest::addRow("%s, B is below A", kind) << lock << QPoint(0, 0) << QPoint(0, OutputHeight);
            QTest::addRow("%s, no output is at 0,0", kind) << lock << QPoint(5000, 5000) << QPoint(9000, 5000);
        }
    }

    void eachSurfaceRequestsItsScreen()
    {
        QFETCH(const bool, lock);
        QFETCH(const QPoint, a);
        QFETCH(const QPoint, b);
        setOutputs(a, b);
        if (lock) {
            lockSession();
        }
        const auto make = lock ? &windowOn<LockSurface> : &windowOn<LayerSurface>;
        const std::unique_ptr<QWindow> onA = make(screenOf("A"));
        const std::unique_ptr<QWindow> onB = make(screenOf("B"));
        onA->show();
        onB->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"A", "B"}));
        QCOMPARE(onA->screen(), screenOf("A"));
        QCOMPARE(onB->screen(), screenOf("B"));
        if (lock) {
            QCOMPARE(onA->position(), a);
            QCOMPARE(onB->position(), b);
        }
    }

    /// The compositor chooses the output of each show, and Qt then knows the screen and the position. Qt moves a plain
    /// window by itself, but not a tool window.
    void layerSurfaceForTheOutputOfTheCompositor_data()
    {
        QTest::addColumn<bool>("tool");
        QTest::newRow("window") << false;
        QTest::newRow("tool") << true;
    }

    void layerSurfaceForTheOutputOfTheCompositor()
    {
        QFETCH(const bool, tool);
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        const std::unique_ptr<QWindow> window = windowOn<LayerSurface>(screenOf("A"));
        if (tool) {
            window->setFlags(Qt::Tool);
        }
        LayerSurface* const surface = LayerSurface::get(window.get());
        surface->setAnchors(LayerSurface::AnchorAll);
        QSignalSpy changed(surface, &LayerSurface::screenChanged);
        surface->letCompositorChooseScreen();
        QVERIFY(surface->isScreenChosenByCompositor());
        QCOMPARE(surface->screen(), nullptr);
        QCOMPARE(changed.size(), 1);
        surface->letCompositorChooseScreen();
        QCOMPARE(changed.size(), 1);
        for (const char* const active : {"B", "A", "B"}) {
            s_server->setActiveOutput(active);
            window->show();
            settle();
            QCOMPARE(s_server->takeRequests(), QByteArrayList({"none"}));
            QTRY_COMPARE(window->screen(), screenOf(active));
            QCOMPARE(window->position(), screenOf(active)->geometry().topLeft());
            window->hide();
            settle();
        }
        // A screen of the program wins again.
        surface->setScreen(screenOf("A"));
        QVERIFY(!surface->isScreenChosenByCompositor());
        window->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"A"}));
        // The output of a shown surface does not change.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("called after show")));
        surface->letCompositorChooseScreen();
        QVERIFY(!surface->isScreenChosenByCompositor());
        QCOMPARE(surface->screen(), screenOf("A"));
    }

    /// The outputs change places after the window got its screen.
    void layoutChangesBeforeTheWindowShows_data()
    {
        QTest::addColumn<bool>("lock");
        QTest::newRow("lock") << true;
        QTest::newRow("layer") << false;
    }

    void layoutChangesBeforeTheWindowShows()
    {
        QFETCH(const bool, lock);
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        if (lock) {
            lockSession();
        }
        const auto make = lock ? &windowOn<LockSurface> : &windowOn<LayerSurface>;
        const std::unique_ptr<QWindow> onA = make(screenOf("A"));
        const std::unique_ptr<QWindow> onB = make(screenOf("B"));
        s_server->moveOutput("A", QPoint(OutputWidth, 0));
        s_server->moveOutput("B", QPoint(0, 0));
        QTRY_COMPARE(screenOf("A")->geometry().topLeft(), QPoint(OutputWidth, 0));
        QTRY_COMPARE(screenOf("B")->geometry().topLeft(), QPoint(0, 0));
        onA->show();
        onB->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"A", "B"}));
    }

    /// The outputs change places during the lock, and a window shows again.
    void layoutChangesDuringTheLock()
    {
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        lockSession();
        const std::unique_ptr<QWindow> onA = windowOn<LockSurface>(screenOf("A"));
        const std::unique_ptr<QWindow> onB = windowOn<LockSurface>(screenOf("B"));
        onA->show();
        onB->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"A", "B"}));
        s_server->moveOutput("A", QPoint(OutputWidth, 0));
        s_server->moveOutput("B", QPoint(0, 0));
        QTRY_COMPARE(screenOf("A")->geometry().topLeft(), QPoint(OutputWidth, 0));
        QTRY_COMPARE(screenOf("B")->geometry().topLeft(), QPoint(0, 0));
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList());
        onA->hide();
        onA->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"A"}));
    }

    /// Qt shows the window of an output that goes away on the primary screen again. That is no second lock surface for
    /// the primary output, which ends the client with an error of the protocol.
    void outputGoesAwayDuringTheLock_data()
    {
        QTest::addColumn<QByteArray>("gone");
        QTest::newRow("primary") << QByteArray("A");
        QTest::newRow("second") << QByteArray("B");
    }

    void outputGoesAwayDuringTheLock()
    {
        QFETCH(const QByteArray, gone);
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        lockSession();
        const std::unique_ptr<QWindow> onA = windowOn<LockSurface>(screenOf("A"));
        const std::unique_ptr<QWindow> onB = windowOn<LockSurface>(screenOf("B"));
        onA->show();
        onB->show();
        settle();
        s_server->takeRequests();
        s_server->removeOutput(gone);
        QTRY_COMPARE(QGuiApplication::screens().size(), 1);
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList());
        // The window has no output any more, also when it shows again.
        QWindow* const window = gone == "A" ? onA.get() : onB.get();
        window->hide();
        window->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList());
        // The output comes back with a window of its own.
        s_server->addOutput("C", QPoint(2 * OutputWidth, 0));
        QTRY_VERIFY(screenOf("C"));
        const std::unique_ptr<QWindow> onC = windowOn<LockSurface>(screenOf("C"));
        onC->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"C"}));
        QCOMPARE(onC->screen(), screenOf("C"));
    }

    /// A lock surface belongs to one output. A layer surface moves to the primary output.
    void outputGoesAwayBeforeTheWindowShows_data()
    {
        QTest::addColumn<bool>("lock");
        QTest::addColumn<QByteArrayList>("requests");
        QTest::newRow("lock") << true << QByteArrayList();
        QTest::newRow("layer") << false << QByteArrayList({"A"});
    }

    void outputGoesAwayBeforeTheWindowShows()
    {
        QFETCH(const bool, lock);
        QFETCH(const QByteArrayList, requests);
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        if (lock) {
            lockSession();
        }
        const std::unique_ptr<QWindow> onB =
            lock ? windowOn<LockSurface>(screenOf("B")) : windowOn<LayerSurface>(screenOf("B"));
        s_server->removeOutput("B");
        QTRY_COMPARE(QGuiApplication::screens().size(), 1);
        onB->show();
        settle();
        QCOMPARE(s_server->takeRequests(), requests);
    }

    /// Two windows for one output. The second one gets no lock surface, and the client keeps the lock.
    void secondLockSurfaceForAnOutput()
    {
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        lockSession();
        std::unique_ptr<QWindow> first = windowOn<LockSurface>(screenOf("B"));
        const std::unique_ptr<QWindow> second = windowOn<LockSurface>(screenOf("B"));
        first->show();
        QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("already has a lock surface")));
        second->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"B"}));
        // The output is free again after the first window is gone.
        first.reset();
        second->hide();
        second->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"B"}));
    }

    /// The window of the last lock can still be there when the next lock starts, and the new lock can get the address
    /// of the old one.
    void nextLockWhileAnOldWindowShows()
    {
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        lockSession();
        const std::unique_ptr<QWindow> old = windowOn<LockSurface>(screenOf("B"));
        old->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"B"}));
        cleanup();
        lockSession();
        const std::unique_ptr<QWindow> window = windowOn<LockSurface>(screenOf("B"));
        window->show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"B"}));
    }

    /// A window with no screen of its own uses the screen that Qt gives it.
    void windowWithoutAScreen()
    {
        setOutputs(QPoint(0, 0), QPoint(OutputWidth, 0));
        lockSession();
        QWindow window;
        QVERIFY(LockSurface::get(&window));
        window.show();
        settle();
        QCOMPARE(s_server->takeRequests(), QByteArrayList({"A"}));
    }
};

int main(int argc, char** argv)
{
    OutputServer server;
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
    TestSurfaceOutput test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_surfaceoutput.moc"
