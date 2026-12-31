// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// What a program inherits from an app that called registerLayerShellPlugin(). Each case needs an application object of
// its own, so the test starts itself again with --app. That process is the app: it runs with the real Wayland platform
// plugin of Qt against an in-process server, starts a program, and prints the value that the program got.

#include <PhosphorWayland/LayerShellPluginLoader.h>
#include <PhosphorWayland/SessionLock.h>

#include "ext-session-lock-v1-server-protocol.h"

#include <QFileInfo>
#include <QGuiApplication>
#include <QProcess>
#include <QTest>
#include <QWindow>

#include <poll.h>
#include <sys/socket.h>
#include <wayland-server.h>

#include <atomic>
#include <cstdio>
#include <optional>
#include <thread>

namespace {

constexpr const char* Variable = "QT_WAYLAND_SHELL_INTEGRATION";

/// A compositor with one output and a session lock, which is the least that the integration loads with.
class Server
{
public:
    Server()
    {
        m_display = wl_display_create();
        wl_display_init_shm(m_display);
        wl_global_create(m_display, &wl_compositor_interface, 4, nullptr, &bindCompositor);
        wl_global_create(m_display, &ext_session_lock_manager_v1_interface, 1, nullptr, &bindLockManager);
        wl_global_create(m_display, &wl_output_interface, 2, nullptr, &bindOutput);
    }

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    ~Server()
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
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0 || !wl_client_create(m_display, fds[0])) {
            return -1;
        }
        m_thread = std::thread([this] {
            wl_event_loop* const loop = wl_display_get_event_loop(m_display);
            pollfd pfd{.fd = wl_event_loop_get_fd(loop), .events = POLLIN, .revents = 0};
            while (!m_stop) {
                ::poll(&pfd, 1, 5);
                wl_event_loop_dispatch(loop, 0);
                wl_display_flush_clients(m_display);
            }
        });
        return fds[1];
    }

private:
    static void destroyResource(wl_client*, wl_resource* resource)
    {
        wl_resource_destroy(resource);
    }

    static void bindCompositor(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        static const struct wl_surface_interface kSurface = [] {
            struct wl_surface_interface i{};
            i.destroy = &destroyResource;
            i.attach = [](wl_client*, wl_resource*, wl_resource*, int32_t, int32_t) { };
            i.damage = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { };
            i.frame = [](wl_client* c, wl_resource*, uint32_t callback) {
                wl_resource_create(c, &wl_callback_interface, 1, callback);
            };
            i.set_opaque_region = [](wl_client*, wl_resource*, wl_resource*) { };
            i.set_input_region = [](wl_client*, wl_resource*, wl_resource*) { };
            i.commit = [](wl_client*, wl_resource*) { };
            i.set_buffer_transform = [](wl_client*, wl_resource*, int32_t) { };
            i.set_buffer_scale = [](wl_client*, wl_resource*, int32_t) { };
            i.damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { };
            return i;
        }();
        static const struct wl_region_interface kRegion = {
            .destroy = &destroyResource,
            .add = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
            .subtract = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
        };
        static const struct wl_compositor_interface kCompositor = [] {
            struct wl_compositor_interface i{};
            i.create_surface = [](wl_client* c, wl_resource* resource, uint32_t surface) {
                wl_resource_set_implementation(
                    wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(resource), surface), &kSurface,
                    nullptr, nullptr);
            };
            i.create_region = [](wl_client* c, wl_resource*, uint32_t region) {
                wl_resource_set_implementation(wl_resource_create(c, &wl_region_interface, 1, region), &kRegion,
                                               nullptr, nullptr);
            };
            return i;
        }();
        wl_resource_set_implementation(
            wl_resource_create(client, &wl_compositor_interface, static_cast<int>(version), id), &kCompositor, nullptr,
            nullptr);
    }

    static void bindLockManager(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        static const struct ext_session_lock_manager_v1_interface kManager = {
            .destroy = &destroyResource,
            .lock = [](wl_client*, wl_resource*, uint32_t) { },
        };
        wl_resource_set_implementation(
            wl_resource_create(client, &ext_session_lock_manager_v1_interface, static_cast<int>(version), id),
            &kManager, nullptr, nullptr);
    }

    static void bindOutput(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        wl_resource* const output = wl_resource_create(client, &wl_output_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(output, nullptr, nullptr, nullptr);
        wl_output_send_geometry(output, 0, 0, 520, 290, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Test", "one",
                                WL_OUTPUT_TRANSFORM_NORMAL);
        wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT, 1920, 1080, 60000);
        wl_output_send_scale(output, 1);
        wl_output_send_done(output);
    }

    std::atomic<bool> m_stop = false;
    std::thread m_thread;
    wl_display* m_display = nullptr;
};

/// Start a program as an app does, with the environment of this process, and print the value that it got.
void printInherited(const char* when)
{
    QProcess program;
    program.start(QStringLiteral("/bin/sh"),
                  {QStringLiteral("-c"), QStringLiteral("printf '<%s>' \"${QT_WAYLAND_SHELL_INTEGRATION-unset}\"")});
    program.waitForFinished();
    std::printf("%s %s\n", when, program.readAllStandardOutput().constData());
}

int runApp(int argc, char** argv)
{
    Server server;
    const int fd = server.start();
    if (fd < 0) {
        return 1;
    }
    qputenv("WAYLAND_SOCKET", QByteArray::number(fd));
    // The plugin of this build, and not one of the system.
    QCoreApplication::addLibraryPath(QFileInfo(QStringLiteral(PHOSPHORWAYLAND_QPA_PLUGIN)).path()
                                     + QStringLiteral("/.."));
    const QByteArrayView call(argv[2]);
    if (call != "after") {
        PhosphorWayland::registerLayerShellPlugin();
    }
    QGuiApplication app(argc, argv);
    if (call == "after") {
        PhosphorWayland::registerLayerShellPlugin();
        PhosphorWayland::registerLayerShellPlugin();
    }
    printInherited("start");
    QWindow window;
    window.create();
    if (call == "again") {
        PhosphorWayland::registerLayerShellPlugin();
    }
    printInherited("window");
    // Only the integration of this library knows the session lock of the server.
    std::printf("platform %s, integration %s\n", qPrintable(QGuiApplication::platformName()),
                PhosphorWayland::SessionLock::isSupported() ? "phosphorwayland" : "other");
    std::fflush(stdout);
    return 0;
}

} // namespace

class TestLayerShellPluginLoader : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void aStartedProgramGetsTheValueOfTheSession_data()
    {
        QTest::addColumn<std::optional<QByteArray>>("session");
        QTest::addColumn<QByteArray>("platform");
        QTest::addColumn<bool>("lateRead");
        QTest::addColumn<QString>("call");
        QTest::addColumn<QByteArrayList>("expected");

        const auto lines = [](const char* start, const char* window, const char* last) {
            return QByteArrayList{QByteArray("start ") + start, QByteArray("window ") + window, last};
        };
        constexpr const char* Loaded = "platform wayland, integration phosphorwayland";
        constexpr const char* Offscreen = "platform offscreen, integration other";
        const auto row = [](const char* name, const std::optional<QByteArray>& session, const char* platform,
                            bool lateRead, const QString& call, const QByteArrayList& expected) {
            QTest::newRow(name) << session << QByteArray(platform) << lateRead << call << expected;
        };
        const QString before = QStringLiteral("before");
        row("no value", {}, "wayland", false, before, lines("<unset>", "<unset>", Loaded));
        row("an empty value", "", "wayland", false, before, lines("<>", "<>", Loaded));
        // A value of the user stays, also when it is the one that the library sets.
        row("the same value", "phosphorwayland", "wayland", false, before,
            lines("<phosphorwayland>", "<phosphorwayland>", Loaded));
        row("a list", "missing;phosphorwayland", "wayland", false, before,
            lines("<missing;phosphorwayland>", "<missing;phosphorwayland>", Loaded));
        // This platform never reads the variable and never loads the plugin.
        row("another platform", {}, "offscreen", false, before, lines("<unset>", "<unset>", Offscreen));
        // Qt reads the variable at the first window here, so it must still be there at the start.
        row("a late read", {}, "wayland", true, before, lines("<phosphorwayland>", "<unset>", Loaded));
        row("a late read of an empty value", "", "wayland", true, before, lines("<phosphorwayland>", "<>", Loaded));
        row("a late read on another platform", {}, "offscreen", true, before, lines("<unset>", "<unset>", Offscreen));
        // Nothing reads the variable any more.
        row("a late read and a second call", {}, "wayland", true, QStringLiteral("again"),
            lines("<phosphorwayland>", "<unset>", Loaded));
        row("a call after the application", {}, "offscreen", false, QStringLiteral("after"),
            lines("<unset>", "<unset>", Offscreen));
    }

    void aStartedProgramGetsTheValueOfTheSession()
    {
        QFETCH(const std::optional<QByteArray>, session);
        QFETCH(const QByteArray, platform);
        QFETCH(const bool, lateRead);
        QFETCH(const QString, call);
        QFETCH(const QByteArrayList, expected);

        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove(QLatin1String(Variable));
        if (session) {
            environment.insert(QLatin1String(Variable), QString::fromLatin1(*session));
        }
        environment.remove(QStringLiteral("QT_WAYLAND_DONT_CHECK_SHELL_INTEGRATION"));
        if (lateRead) {
            environment.insert(QStringLiteral("QT_WAYLAND_DONT_CHECK_SHELL_INTEGRATION"), QStringLiteral("1"));
        }
        environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QString::fromLatin1(platform));

        QProcess app;
        app.setProcessEnvironment(environment);
        app.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--app"), call});
        QVERIFY(app.waitForFinished());
        const QByteArray errors = app.readAllStandardError();
        QCOMPARE(app.exitStatus(), QProcess::NormalExit);
        QVERIFY2(app.exitCode() == 0, errors.constData());
        QCOMPARE(app.readAllStandardOutput().trimmed().split('\n'), expected);
    }
};

int main(int argc, char** argv)
{
    if (argc > 2 && qstrcmp(argv[1], "--app") == 0) {
        return runApp(argc, argv);
    }
    QCoreApplication app(argc, argv);
    TestLayerShellPluginLoader test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_layershellpluginloader.moc"
