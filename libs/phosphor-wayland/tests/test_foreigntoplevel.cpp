// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// ForeignToplevelManager with windows that are open before the program starts, with the real Wayland platform plugin of
// Qt against an in-process server. Qt waits for the server when it starts, so the server runs in a thread of its own.

#include <PhosphorWayland/ForeignToplevel.h>

#include "ext-session-lock-v1-server-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-server-protocol.h"

#include <QFileInfo>
#include <QGuiApplication>
#include <QTest>

#include <poll.h>
#include <sys/socket.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

using PhosphorWayland::ForeignToplevel;
using PhosphorWayland::ForeignToplevelManager;

namespace {

/// A compositor with two open windows, which it sends to each client that binds the manager.
class ToplevelServer
{
public:
    ToplevelServer()
    {
        m_display = wl_display_create();
        wl_display_init_shm(m_display);
        wl_global_create(m_display, &wl_compositor_interface, 4, this, &bindNothing<&wl_compositor_interface>);
        // The integration loads only when the server has a layer shell or a session lock.
        wl_global_create(m_display, &ext_session_lock_manager_v1_interface, 1, this, &bindSessionLockManager);
        wl_global_create(m_display, &wl_output_interface, 2, this, &bindOutput);
        createManagerGlobal();
    }

    ToplevelServer(const ToplevelServer&) = delete;
    ToplevelServer& operator=(const ToplevelServer&) = delete;

    ~ToplevelServer()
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

    /// Open one more window, as a program that starts later does.
    void openWindow(const char* title, const char* appId)
    {
        const std::scoped_lock lock(m_mutex);
        for (wl_resource* const manager : m_managers) {
            sendWindow(manager, title, appId);
        }
        wl_display_flush_clients(m_display);
    }
    void removeManagerGlobal()
    {
        const std::scoped_lock lock(m_mutex);
        wl_global_destroy(m_managerGlobal);
        wl_display_flush_clients(m_display);
    }
    void addManagerGlobal()
    {
        const std::scoped_lock lock(m_mutex);
        createManagerGlobal();
        wl_display_flush_clients(m_display);
    }
    /// How many manager objects the client has.
    int managerCount()
    {
        const std::scoped_lock lock(m_mutex);
        return static_cast<int>(m_managers.size());
    }

private:
    void createManagerGlobal()
    {
        m_managerGlobal =
            wl_global_create(m_display, &zwlr_foreign_toplevel_manager_v1_interface, 3, this, &bindManager);
    }

    template<const wl_interface* Interface>
    static void bindNothing(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        wl_resource_set_implementation(wl_resource_create(client, Interface, static_cast<int>(version), id), nullptr,
                                       nullptr, nullptr);
    }

    static void bindSessionLockManager(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        static const struct ext_session_lock_manager_v1_interface kManager = {
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
            .lock = [](wl_client*, wl_resource*, uint32_t) { },
        };
        wl_resource* const resource =
            wl_resource_create(client, &ext_session_lock_manager_v1_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &kManager, nullptr, nullptr);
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

    static void sendWindow(wl_resource* manager, const char* title, const char* appId)
    {
        static const struct zwlr_foreign_toplevel_handle_v1_interface kHandle = []() {
            struct zwlr_foreign_toplevel_handle_v1_interface i{};
            i.destroy = [](wl_client*, wl_resource* resource) {
                wl_resource_destroy(resource);
            };
            return i;
        }();
        wl_resource* const handle =
            wl_resource_create(wl_resource_get_client(manager), &zwlr_foreign_toplevel_handle_v1_interface,
                               wl_resource_get_version(manager), 0);
        wl_resource_set_implementation(handle, &kHandle, nullptr, nullptr);
        zwlr_foreign_toplevel_manager_v1_send_toplevel(manager, handle);
        zwlr_foreign_toplevel_handle_v1_send_title(handle, title);
        zwlr_foreign_toplevel_handle_v1_send_app_id(handle, appId);
        zwlr_foreign_toplevel_handle_v1_send_done(handle);
    }

    static void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        static const struct zwlr_foreign_toplevel_manager_v1_interface kManager = {
            .stop =
                [](wl_client*, wl_resource* resource) {
                    zwlr_foreign_toplevel_manager_v1_send_finished(resource);
                    wl_resource_destroy(resource);
                },
        };
        auto* const self = static_cast<ToplevelServer*>(data);
        wl_resource* const manager =
            wl_resource_create(client, &zwlr_foreign_toplevel_manager_v1_interface, static_cast<int>(version), id);
        self->m_managers.append(manager);
        wl_resource_set_implementation(manager, &kManager, self, [](wl_resource* dying) {
            static_cast<ToplevelServer*>(wl_resource_get_user_data(dying))->m_managers.removeOne(dying);
        });
        sendWindow(manager, "Notes", "org.example.notes");
        sendWindow(manager, "Terminal", "org.example.terminal");
    }

    std::mutex m_mutex;
    std::atomic<bool> m_stop = false;
    std::thread m_thread;
    wl_display* m_display = nullptr;
    wl_global* m_managerGlobal = nullptr;
    QList<wl_resource*> m_managers;
};

ToplevelServer* s_server = nullptr;

QStringList appIds(const ForeignToplevelManager& manager)
{
    QStringList ids;
    for (const ForeignToplevel* const toplevel : manager.toplevels()) {
        ids.append(toplevel->appId());
    }
    return ids;
}

} // namespace

class TestForeignToplevel : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    /// A manager that goes sends `stop`, and it frees its object when the answer of the compositor comes. Read this
    /// answer, or the object looks like a leak when the program ends first.
    void cleanup()
    {
        QTRY_COMPARE(s_server->managerCount(), 0);
        wl_display_roundtrip(qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()->display());
    }

    void theManagerListsTheWindowsThatWereOpenBefore()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("wayland"));
        QTRY_VERIFY(ForeignToplevelManager::isSupported());
        // A program does other work before it makes the manager, and Qt handles events in that time.
        wl_display* const display = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()->display();
        for (int i = 0; i < 3; ++i) {
            wl_display_roundtrip(display);
            QCoreApplication::processEvents();
        }

        const ForeignToplevelManager manager;
        const QStringList before{QStringLiteral("org.example.notes"), QStringLiteral("org.example.terminal")};
        QTRY_COMPARE(appIds(manager), before);
        QCOMPARE(manager.toplevels().constFirst()->title(), QStringLiteral("Notes"));

        s_server->openWindow("Files", "org.example.files");
        QTRY_COMPARE(appIds(manager), before + QStringList{QStringLiteral("org.example.files")});
        QVERIFY(ForeignToplevelManager::isSupported());
    }

    void eachManagerListsTheWindows()
    {
        const QStringList before{QStringLiteral("org.example.notes"), QStringLiteral("org.example.terminal")};
        const QStringList after = before + QStringList{QStringLiteral("org.example.files")};
        QTRY_COMPARE(s_server->managerCount(), 0);
        ForeignToplevelManager first;
        QTRY_COMPARE(appIds(first), before);
        {
            const ForeignToplevelManager second;
            QTRY_COMPARE(appIds(second), before);
        }
        // The end of one manager leaves the other one alone, and the compositor has one object less.
        QTRY_COMPARE(s_server->managerCount(), 1);
        s_server->openWindow("Files", "org.example.files");
        QTRY_COMPARE(appIds(first), after);

        // A manager that stopped lists no new window. The global is still there for the next one.
        first.stop();
        QTRY_COMPARE(s_server->managerCount(), 0);
        QVERIFY(ForeignToplevelManager::isSupported());
        const ForeignToplevelManager third;
        QTRY_COMPARE(appIds(third), before);
        QCOMPARE(appIds(first), after);
    }

    void aManagerLivesThroughAGlobalThatComesAgain()
    {
        const QStringList before{QStringLiteral("org.example.notes"), QStringLiteral("org.example.terminal")};
        QTRY_COMPARE(s_server->managerCount(), 0);
        auto old = std::make_unique<ForeignToplevelManager>();
        QTRY_COMPARE(appIds(*old), before);

        s_server->removeManagerGlobal();
        QTRY_VERIFY(!ForeignToplevelManager::isSupported());
        const ForeignToplevelManager none;
        s_server->addManagerGlobal();
        QTRY_VERIFY(ForeignToplevelManager::isSupported());
        const ForeignToplevelManager next;
        QTRY_COMPARE(appIds(next), before);

        // The old object still sends when its manager goes, and the new manager continues.
        s_server->openWindow("Files", "org.example.files");
        old.reset();
        QTRY_COMPARE(s_server->managerCount(), 1);
        QTRY_COMPARE(appIds(next), before + QStringList{QStringLiteral("org.example.files")});
        QVERIFY(none.toplevels().isEmpty());
    }
};

int main(int argc, char** argv)
{
    ToplevelServer server;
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
    TestForeignToplevel test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_foreigntoplevel.moc"
