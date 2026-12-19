// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// XdgActivation against an in-process libwayland server that serves
// xdg_activation_v1, wl_seat and wl_compositor. The server records what each
// token request carried and answers each commit, at once or when the test
// says so.
//
// The offscreen platform has no Wayland connection of Qt's. The tests drive
// the functions that follow Qt's display (xdgactivation_internal.h) with a
// test registry and two fake servers instead, as Qt's signals do on a
// reconnect. What only Qt itself does (the order and the content of its
// signals) needs a live check in a nested compositor with
// QT_WAYLAND_RECONNECT=1.

#include <PhosphorWayland/XdgActivation.h>

#include "FakeWaylandServer.h"
#include "xdg-activation-v1-server-protocol.h"
#include "xdgactivation_internal.h"

#include <QFuture>
#include <QPointer>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QWindow>

#include <wayland-server-protocol.h>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

using PhosphorWayland::XdgActivation;

namespace {

class ActivationServer;

/// What one xdg_activation_token_v1 received.
struct TokenRecord
{
    ActivationServer* server = nullptr;
    wl_resource* resource = nullptr;
    QString appId;
    bool hasAppId = false;
    uint32_t serial = 0;
    bool hasSerial = false;
    bool hasSeat = false;
    bool hasSurface = false;
    bool committed = false;
    bool destroyed = false;
};

class ActivationServer : public FakeWaylandServer
{
public:
    ~ActivationServer()
    {
        shutdown();
        withdrawActivation();
        if (seatGlobal) {
            wl_global_destroy(seatGlobal);
        }
        if (compositorGlobal) {
            wl_global_destroy(compositorGlobal);
        }
    }

    /// Add an xdg_activation_v1 global. A compositor may advertise more
    /// than one.
    wl_global* advertiseActivation()
    {
        activationGlobals.push_back(wl_global_create(display, &xdg_activation_v1_interface, 1, this, &bindActivation));
        return activationGlobals.back();
    }

    /// Remove one xdg_activation_v1 global.
    void withdrawActivation(wl_global* global)
    {
        if (std::erase(activationGlobals, global) > 0) {
            wl_global_destroy(global);
        }
    }

    /// Remove every xdg_activation_v1 global.
    void withdrawActivation()
    {
        for (wl_global* global : std::exchange(activationGlobals, {})) {
            wl_global_destroy(global);
        }
    }

    void advertiseSeatAndCompositor()
    {
        seatGlobal = wl_global_create(display, &wl_seat_interface, 1, this, &bindSeat);
        compositorGlobal = wl_global_create(display, &wl_compositor_interface, 1, this, &bindCompositor);
    }

    /// Send the token for the record at @p index. False when there is no
    /// live token object at that index.
    [[nodiscard]] bool answer(std::size_t index, const char* token)
    {
        if (index >= tokens.size() || !tokens[index]->resource) {
            return false;
        }
        xdg_activation_token_v1_send_done(tokens[index]->resource, token);
        return true;
    }

    bool answerOnCommit = true;
    int answered = 0;
    std::vector<std::unique_ptr<TokenRecord>> tokens;

private:
    static void bindActivation(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        auto* res = wl_resource_create(client, &xdg_activation_v1_interface, static_cast<int>(version), id);
        static constexpr struct xdg_activation_v1_interface kImpl = {
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
            .get_activation_token = &ActivationServer::getActivationToken,
            .activate = [](wl_client*, wl_resource*, const char*, wl_resource*) { },
        };
        wl_resource_set_implementation(res, &kImpl, data, nullptr);
    }

    static TokenRecord* record(wl_resource* resource)
    {
        return static_cast<TokenRecord*>(wl_resource_get_user_data(resource));
    }

    static void getActivationToken(wl_client* client, wl_resource* manager, uint32_t id)
    {
        auto* self = static_cast<ActivationServer*>(wl_resource_get_user_data(manager));
        auto* res =
            wl_resource_create(client, &xdg_activation_token_v1_interface, wl_resource_get_version(manager), id);
        auto entry = std::make_unique<TokenRecord>();
        entry->server = self;
        entry->resource = res;
        static constexpr struct xdg_activation_token_v1_interface kTokenImpl = {
            .set_serial =
                [](wl_client*, wl_resource* r, uint32_t serial, wl_resource* seat) {
                    record(r)->serial = serial;
                    record(r)->hasSerial = true;
                    record(r)->hasSeat = seat != nullptr;
                },
            .set_app_id =
                [](wl_client*, wl_resource* r, const char* appId) {
                    record(r)->appId = QString::fromUtf8(appId);
                    record(r)->hasAppId = true;
                },
            .set_surface =
                [](wl_client*, wl_resource* r, wl_resource* surface) {
                    record(r)->hasSurface = surface != nullptr;
                },
            .commit =
                [](wl_client*, wl_resource* r) {
                    TokenRecord* rec = record(r);
                    rec->committed = true;
                    if (rec->server->answerOnCommit) {
                        const QByteArray token = "token-" + QByteArray::number(++rec->server->answered);
                        xdg_activation_token_v1_send_done(r, token.constData());
                    }
                },
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kTokenImpl, entry.get(), [](wl_resource* r) {
            TokenRecord* rec = record(r);
            rec->destroyed = true;
            rec->resource = nullptr;
        });
        self->tokens.push_back(std::move(entry));
    }

    static void bindSeat(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        auto* res = wl_resource_create(client, &wl_seat_interface, static_cast<int>(version), id);
        static constexpr struct wl_seat_interface kImpl = {};
        wl_resource_set_implementation(res, &kImpl, nullptr, nullptr);
    }

    static void bindCompositor(wl_client* client, void*, uint32_t version, uint32_t id)
    {
        auto* res = wl_resource_create(client, &wl_compositor_interface, static_cast<int>(version), id);
        static const struct wl_compositor_interface kImpl = [] {
            struct wl_compositor_interface impl = {};
            impl.create_surface = [](wl_client* c, wl_resource* compositor, uint32_t surfaceId) {
                auto* surface =
                    wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(compositor), surfaceId);
                // Only destroy: the tests make no other request on it.
                static const struct wl_surface_interface kSurfaceImpl = [] {
                    struct wl_surface_interface surfaceImpl = {};
                    surfaceImpl.destroy = [](wl_client*, wl_resource* r) {
                        wl_resource_destroy(r);
                    };
                    return surfaceImpl;
                }();
                wl_resource_set_implementation(surface, &kSurfaceImpl, nullptr, nullptr);
            };
            return impl;
        }();
        wl_resource_set_implementation(res, &kImpl, nullptr, nullptr);
    }

    std::vector<wl_global*> activationGlobals;
    wl_global* seatGlobal = nullptr;
    wl_global* compositorGlobal = nullptr;
};

/// The client side of the seat and a surface, bound by the test itself, as Qt
/// would have them.
struct ClientObjects
{
    wl_registry* registry = nullptr;
    wl_seat* seat = nullptr;
    wl_compositor* compositor = nullptr;
    wl_surface* surface = nullptr;
    /// False when the connection had an error while the objects were bound.
    bool ok = false;

    explicit ClientObjects(ActivationServer& server)
    {
        registry = wl_display_get_registry(server.clientDisplay);
        static constexpr wl_registry_listener kListener = {
            .global =
                [](void* data, wl_registry* reg, uint32_t name, const char* interface, uint32_t) {
                    auto* self = static_cast<ClientObjects*>(data);
                    if (qstrcmp(interface, wl_seat_interface.name) == 0) {
                        self->seat = static_cast<wl_seat*>(wl_registry_bind(reg, name, &wl_seat_interface, 1));
                    } else if (qstrcmp(interface, wl_compositor_interface.name) == 0) {
                        self->compositor =
                            static_cast<wl_compositor*>(wl_registry_bind(reg, name, &wl_compositor_interface, 1));
                    }
                },
            .global_remove = [](void*, wl_registry*, uint32_t) { },
        };
        wl_registry_add_listener(registry, &kListener, this);
        ok = server.pump();
        if (ok && compositor) {
            surface = wl_compositor_create_surface(compositor);
        }
        ok = ok && server.pump();
    }

    ~ClientObjects()
    {
        if (surface) {
            wl_surface_destroy(surface);
        }
        if (compositor) {
            wl_compositor_destroy(compositor);
        }
        if (seat) {
            wl_seat_destroy(seat);
        }
        wl_registry_destroy(registry);
    }
};

QString resultOf(const QFuture<QString>& future)
{
    if (!future.isFinished() || future.resultCount() != 1) {
        return QStringLiteral("<unfinished>");
    }
    return future.result();
}

using PhosphorWayland::ActivationState;

/// An ActivationState that follows Qt's display, with the supports that
/// `changed` reported.
struct QtPath
{
    QtPath()
    {
        state.context = &context;
        state.changed = [](void* data, bool supported) {
            static_cast<QtPath*>(data)->changes.push_back(supported);
        };
        state.changedData = this;
    }
    ~QtPath()
    {
        PhosphorWayland::teardownActivation(state, PhosphorWayland::ActivationLeave::DestroyAndFlush);
    }
    Q_DISABLE_COPY_MOVE(QtPath)

    QObject context;
    ActivationState state;
    std::vector<bool> changes;
};

/// The registry of Qt's display on one fake connection: it gives each global
/// and each removal to the state as QWaylandDisplay's signals do.
class QtRegistry
{
public:
    QtRegistry(wl_display* display, ActivationState& state)
        : m_display(display)
        , m_state(state)
        , m_registry(wl_display_get_registry(display))
    {
        static constexpr wl_registry_listener kListener = {
            .global =
                [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
                    auto* self = static_cast<QtRegistry*>(data);
                    PhosphorWayland::activationGlobalAdded(self->m_state, self->m_display, registry, name, interface,
                                                           version);
                },
            .global_remove =
                [](void* data, wl_registry*, uint32_t name) {
                    PhosphorWayland::activationGlobalRemoved(static_cast<QtRegistry*>(data)->m_state, name);
                },
        };
        wl_registry_add_listener(m_registry, &kListener, this);
    }
    ~QtRegistry()
    {
        wl_registry_destroy(m_registry);
    }
    Q_DISABLE_COPY_MOVE(QtRegistry)

private:
    wl_display* m_display;
    ActivationState& m_state;
    wl_registry* m_registry;
};

/// The client proxies of a connection that the state left. Nothing destroys
/// them on the wire, as Qt keeps a replaced connection allocated. The test
/// frees them before the connection goes. take() records them while the
/// state still owns them, and arm() hands them over once the state left
/// them, so that a test that fails in between frees each proxy once.
struct LeftProxies
{
    ~LeftProxies()
    {
        for (std::size_t i = 0; i < armed; ++i) {
            wl_proxy_destroy(proxies[i]);
        }
    }
    void take(ActivationState& state)
    {
        proxies.push_back(reinterpret_cast<wl_proxy*>(state.manager));
        for (const auto& entry : state.pending) {
            proxies.push_back(reinterpret_cast<wl_proxy*>(entry->token));
        }
    }
    void arm()
    {
        armed = proxies.size();
    }
    std::vector<wl_proxy*> proxies;
    std::size_t armed = 0;
};

QFuture<QString> requestOn(ActivationState& state)
{
    return PhosphorWayland::sendActivationRequest(state, QString(), nullptr, nullptr, 0);
}

} // namespace

class TestXdgActivation : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void inertWithoutDisplay()
    {
        XdgActivation activation(nullptr, nullptr);
        QVERIFY(!activation.isSupported());
        const QFuture<QString> future = activation.requestToken({.appId = QStringLiteral("org.example.App")});
        QVERIFY(future.isFinished());
        QCOMPARE(resultOf(future), QString());
    }

    void unsupportedWithoutTheGlobal()
    {
        ActivationServer server;
        XdgActivation activation(server.clientDisplay, nullptr);
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);
        QVERIFY(server.pump());
        QVERIFY(!activation.isSupported());
        QCOMPARE(supported.count(), 0);
        QCOMPARE(resultOf(activation.requestToken({})), QString());
        QVERIFY(server.pump());
        QVERIFY(server.tokens.empty());
    }

    void supportedOnceTheCompositorAnswers()
    {
        ActivationServer server;
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);
        QVERIFY(!activation.isSupported());
        QVERIFY(server.pump());
        QVERIFY(activation.isSupported());
        QVERIFY(activation.property("supported").toBool());
        QCOMPARE(supported.count(), 1);
        QCOMPARE(supported.at(0).at(0).toBool(), true);
    }

    void tokenCarriesTheRequest()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.advertiseSeatAndCompositor();
        ClientObjects objects(server);
        QVERIFY(objects.ok);
        QVERIFY(objects.seat);
        QVERIFY(objects.surface);
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        const QFuture<QString> future = activation.requestToken({
            .appId = QStringLiteral("org.example.App"),
            .surface = objects.surface,
            .seat = objects.seat,
            .serial = 42,
        });
        QVERIFY(!future.isFinished());
        QVERIFY(server.pump());

        QCOMPARE(resultOf(future), QStringLiteral("token-1"));
        QCOMPARE(server.tokens.size(), std::size_t(1));
        const TokenRecord& sent = *server.tokens.front();
        QVERIFY(sent.committed);
        QVERIFY(sent.hasAppId);
        QCOMPARE(sent.appId, QStringLiteral("org.example.App"));
        QVERIFY(sent.hasSerial);
        QCOMPARE(sent.serial, 42u);
        QVERIFY(sent.hasSeat);
        QVERIFY(sent.hasSurface);
        // The client destroys the token object once it has the token.
        QVERIFY(sent.destroyed);
    }

    void emptyFieldsAreNotSent()
    {
        ActivationServer server;
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        // A serial without a seat is not sent: the request names both or none.
        const QFuture<QString> future = activation.requestToken({.serial = 7});
        QVERIFY(server.pump());

        QCOMPARE(resultOf(future), QStringLiteral("token-1"));
        QCOMPARE(server.tokens.size(), std::size_t(1));
        const TokenRecord& sent = *server.tokens.front();
        QVERIFY(sent.committed);
        QVERIFY(!sent.hasAppId);
        QVERIFY(!sent.hasSerial);
        QVERIFY(!sent.hasSurface);
    }

    void answersReachTheirOwnRequests()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        const QFuture<QString> first = activation.requestToken({.appId = QStringLiteral("org.example.First")});
        const QFuture<QString> second = activation.requestToken({.appId = QStringLiteral("org.example.Second")});
        QVERIFY(server.pump());
        QCOMPARE(server.tokens.size(), std::size_t(2));
        QVERIFY(!first.isFinished());
        QVERIFY(!second.isFinished());

        QVERIFY(server.answer(1, "second-token"));
        QVERIFY(server.pump());
        QVERIFY(!first.isFinished());
        QCOMPARE(resultOf(second), QStringLiteral("second-token"));

        QVERIFY(server.answer(0, "first-token"));
        QVERIFY(server.pump());
        QCOMPARE(resultOf(first), QStringLiteral("first-token"));
    }

    void removedGlobalMakesItUnsupported()
    {
        ActivationServer server;
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);

        server.withdrawActivation();
        QVERIFY(server.pump());
        QVERIFY(!activation.isSupported());
        QCOMPARE(supported.count(), 1);
        QCOMPARE(supported.at(0).at(0).toBool(), false);
        QCOMPARE(resultOf(activation.requestToken({})), QString());

        server.advertiseActivation();
        QVERIFY(server.pump());
        QVERIFY(activation.isSupported());
        QCOMPARE(supported.count(), 2);
        QCOMPARE(supported.at(1).at(0).toBool(), true);
        const QFuture<QString> future = activation.requestToken({});
        QVERIFY(server.pump());
        QCOMPARE(resultOf(future), QStringLiteral("token-1"));
    }

    void destructionFinishesOpenRequests()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        auto activation = std::make_unique<XdgActivation>(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        const QFuture<QString> future = activation->requestToken({.appId = QStringLiteral("org.example.App")});
        QVERIFY(server.pump());
        QVERIFY(!future.isFinished());

        activation.reset();
        QCOMPARE(resultOf(future), QString());
        QVERIFY(server.pump());
        QCOMPARE(server.tokens.size(), std::size_t(1));
        QVERIFY(server.tokens.front()->destroyed);
    }

    void continuationCanAskForTheNextToken()
    {
        ActivationServer server;
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        QFuture<QString> second;
        QString firstToken;
        QFuture<QString> first = activation.requestToken({});
        // Without a context the continuation runs where the promise finishes:
        // inside the dispatch of the done event.
        auto chained = first.then([&](const QString& token) {
            firstToken = token;
            second = activation.requestToken({});
        });
        QVERIFY(server.pump());
        QCOMPARE(firstToken, QStringLiteral("token-1"));
        QVERIFY(chained.isFinished());
        QVERIFY(server.pump());
        QCOMPARE(resultOf(second), QStringLiteral("token-2"));
    }

    void removedGlobalKeepsOpenRequests()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        const QFuture<QString> future = activation.requestToken({.appId = QStringLiteral("org.example.App")});
        QVERIFY(server.pump());
        QVERIFY(!future.isFinished());

        // The token object outlives its manager, and the compositor can
        // still answer it.
        server.withdrawActivation();
        QVERIFY(server.pump());
        QVERIFY(!activation.isSupported());
        QVERIFY(!future.isFinished());
        QVERIFY(server.answer(0, "after-removal"));
        QVERIFY(server.pump());
        QCOMPARE(resultOf(future), QStringLiteral("after-removal"));
    }

    void malformedTokensAreRefused_data()
    {
        QTest::addColumn<QByteArray>("token");
        QTest::addColumn<QString>("expected");
        QTest::newRow("plain") << QByteArray("abc-123_XYZ") << QStringLiteral("abc-123_XYZ");
        QTest::newRow("longest") << QByteArray(1024, 'a') << QString(1024, QLatin1Char('a'));
        QTest::newRow("too long") << QByteArray(1025, 'a') << QString();
        QTest::newRow("newline") << QByteArray("abc\ndef") << QString();
        QTest::newRow("escape") << QByteArray("abc\x1b[0m") << QString();
        QTest::newRow("delete") << QByteArray("abc\x7f") << QString();
        QTest::newRow("invalid UTF-8") << QByteArray("abc\xff") << QString();
        QTest::newRow("C1 control") << QByteArray("abc\xc2\x85") << QString();
        QTest::newRow("non-ASCII") << QByteArray("t\xc3\xb6ken-\xe2\x82\xac") << QStringLiteral("t\u00f6ken-\u20ac");
    }

    void appIdThatNamesNoApplicationIsNotSent_data()
    {
        QTest::addColumn<QString>("appId");
        QTest::addColumn<bool>("sent");
        QTest::newRow("desktop file ID") << QStringLiteral("org.example.App") << true;
        QTest::newRow("longest") << QString(255, QLatin1Char('a')) << true;
        QTest::newRow("too long") << QString(256, QLatin1Char('a')) << false;
        QTest::newRow("a hint of 5000 characters") << QString(5000, QLatin1Char('a')) << false;
        QTest::newRow("newline") << QStringLiteral("org.example\nApp") << false;
    }

    // A desktop-entry hint comes from any program on the session bus. One of
    // a few KiB does not fit in a Wayland message and would end the
    // connection, so it is not sent. The request still goes out.
    void appIdThatNamesNoApplicationIsNotSent()
    {
        QFETCH(QString, appId);
        QFETCH(bool, sent);
        ActivationServer server;
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        const QFuture<QString> future = activation.requestToken({.appId = appId});
        QVERIFY(server.pump());
        QCOMPARE(server.tokens.size(), std::size_t(1));
        QCOMPARE(server.tokens.front()->hasAppId, sent);
        if (sent) {
            QCOMPARE(server.tokens.front()->appId, appId);
        }
        QCOMPARE(resultOf(future), QStringLiteral("token-1"));
    }

    // A caller that stops waiting cancels the future, and the request object
    // goes with the next event loop pass, not at teardown.
    void cancelEndsTheRequest()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        QFuture<QString> future = activation.requestToken({});
        const QFuture<QString> other = activation.requestToken({});
        QVERIFY(server.pump());
        QCOMPARE(server.tokens.size(), std::size_t(2));

        future.cancel();
        QTRY_VERIFY([&] {
            return server.pump() && server.tokens.front()->destroyed;
        }());
        QVERIFY(future.isCanceled());
        QVERIFY(future.isFinished());
        QVERIFY(!server.tokens.back()->destroyed);
        QVERIFY(!server.answer(0, "late"));

        // The other request is untouched.
        QVERIFY(server.answer(1, "second"));
        QVERIFY(server.pump());
        QCOMPARE(resultOf(other), QStringLiteral("second"));
    }

    void malformedTokensAreRefused()
    {
        QFETCH(QByteArray, token);
        QFETCH(QString, expected);
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        const QFuture<QString> future = activation.requestToken({});
        QVERIFY(server.pump());
        QVERIFY(server.answer(0, token.constData()));
        QVERIFY(server.pump());
        QCOMPARE(resultOf(future), expected);
    }

    void secondGlobalTakesOverWhenTheBoundOneGoes()
    {
        ActivationServer server;
        wl_global* first = server.advertiseActivation();
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        QVERIFY(activation.isSupported());
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);

        server.withdrawActivation(first);
        QVERIFY(server.pump());
        QVERIFY(activation.isSupported());
        QCOMPARE(supported.count(), 0);
        const QFuture<QString> future = activation.requestToken({});
        QVERIFY(server.pump());
        QCOMPARE(resultOf(future), QStringLiteral("token-1"));
    }

    // libwayland drops an event for a proxy that the client has destroyed, so
    // no handler of the destroyed object runs. Under ASan this pins that the
    // late answer touches no freed memory.
    void answerAfterDestructionIsDropped()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        auto activation = std::make_unique<XdgActivation>(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        const QFuture<QString> future = activation->requestToken({});
        QVERIFY(server.pump());

        // The answer is on the wire before the client destroys its objects.
        QVERIFY(server.answer(0, "late-token"));
        wl_display_flush_clients(server.display);
        activation.reset();
        QCOMPARE(resultOf(future), QString());
        QVERIFY(server.pump());
        QCOMPARE(resultOf(future), QString());
    }

    void continuationCanDestroyTheObject()
    {
        ActivationServer server;
        server.advertiseActivation();
        auto activation = std::make_unique<XdgActivation>(server.clientDisplay, nullptr);
        QVERIFY(server.pump());

        QFuture<QString> first = activation->requestToken({});
        const QFuture<QString> second = activation->requestToken({});
        // Runs inside the dispatch of the first done event.
        auto chained = first.then([&](const QString&) {
            activation.reset();
        });
        QVERIFY(server.pump());
        QVERIFY(!activation);
        QVERIFY(chained.isFinished());
        QCOMPARE(resultOf(first), QStringLiteral("token-1"));
        QVERIFY(second.isFinished());
        QCOMPARE(second.resultCount(), 1);
    }

    void movesToANewDisplay()
    {
        ActivationServer before;
        before.advertiseActivation();
        before.answerOnCommit = false;
        ActivationServer after;
        after.advertiseActivation();
        XdgActivation activation(before.clientDisplay, nullptr);
        QVERIFY(before.pump());
        QVERIFY(activation.isSupported());
        const QFuture<QString> open = activation.requestToken({});
        QVERIFY(before.pump());
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);

        // The caller replaces the connection, which is still connected: the
        // request on the old one can no longer be answered, and the old one
        // gets the destroy requests.
        activation.setDisplay(after.clientDisplay);
        QCOMPARE(resultOf(open), QString());
        QVERIFY(before.pump());
        QVERIFY(before.tokens.front()->destroyed);
        QVERIFY(!activation.isSupported());
        QCOMPARE(supported.count(), 1);
        QCOMPARE(supported.at(0).at(0).toBool(), false);

        QVERIFY(after.pump());
        QVERIFY(activation.isSupported());
        QCOMPARE(supported.count(), 2);
        QCOMPARE(supported.at(1).at(0).toBool(), true);
        const QFuture<QString> next = activation.requestToken({});
        QVERIFY(after.pump());
        QCOMPARE(resultOf(next), QStringLiteral("token-1"));
        QCOMPARE(after.tokens.size(), std::size_t(1));
        QCOMPARE(before.tokens.size(), std::size_t(1));
    }

    void sameDisplayChangesNothing()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        const QFuture<QString> open = activation.requestToken({});
        QVERIFY(server.pump());
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);

        activation.setDisplay(server.clientDisplay);
        QVERIFY(server.pump());
        QCOMPARE(supported.count(), 0);
        QVERIFY(activation.isSupported());
        QVERIFY(!open.isFinished());
        QVERIFY(server.answer(0, "kept"));
        QVERIFY(server.pump());
        QCOMPARE(resultOf(open), QStringLiteral("kept"));
    }

    void nullDisplayMakesItInert()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        const QFuture<QString> open = activation.requestToken({});
        QVERIFY(server.pump());
        QSignalSpy supported(&activation, &XdgActivation::supportedChanged);

        activation.setDisplay(nullptr);
        QCOMPARE(resultOf(open), QString());
        QVERIFY(!activation.isSupported());
        QCOMPARE(supported.count(), 1);
        QCOMPARE(supported.at(0).at(0).toBool(), false);
        QVERIFY(server.pump());
        QVERIFY(server.tokens.front()->destroyed);
        QCOMPARE(resultOf(activation.requestToken({})), QString());
        QVERIFY(server.pump());
        QCOMPARE(server.tokens.size(), std::size_t(1));
    }

    // A supportedChanged slot may destroy the object: nothing touches it
    // after the signal.
    void slotCanDestroyTheObjectWhenTheGlobalGoes()
    {
        ActivationServer server;
        server.advertiseActivation();
        server.answerOnCommit = false;
        auto* activation = new XdgActivation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        const QFuture<QString> open = activation->requestToken({});
        QVERIFY(server.pump());
        QPointer<XdgActivation> alive(activation);
        connect(activation, &XdgActivation::supportedChanged, activation, [activation](bool) {
            delete activation;
        });

        server.withdrawActivation();
        QVERIFY(server.pump());
        QVERIFY(!alive);
        QCOMPARE(resultOf(open), QString());
    }

    void slotCanDestroyTheObjectOnSetDisplay()
    {
        ActivationServer before;
        before.advertiseActivation();
        before.answerOnCommit = false;
        ActivationServer after;
        auto* activation = new XdgActivation(before.clientDisplay, nullptr);
        QVERIFY(before.pump());
        const QFuture<QString> open = activation->requestToken({});
        QVERIFY(before.pump());
        QPointer<XdgActivation> alive(activation);
        connect(activation, &XdgActivation::supportedChanged, activation, [activation](bool) {
            delete activation;
        });

        activation->setDisplay(after.clientDisplay);
        QVERIFY(!alive);
        QCOMPARE(resultOf(open), QString());
        QVERIFY(before.pump());
        QVERIFY(after.pump());
    }

    // A continuation that setDisplay() runs asks for the next token. Nothing
    // of it reaches the old display, and the new one is not bound yet.
    void continuationOfSetDisplayAsksTheNewDisplay()
    {
        ActivationServer before;
        before.advertiseActivation();
        before.answerOnCommit = false;
        ActivationServer after;
        after.advertiseActivation();
        XdgActivation activation(before.clientDisplay, nullptr);
        QVERIFY(before.pump());
        QFuture<QString> next;
        const QFuture<void> done = activation.requestToken({}).then([&](const QString&) {
            next = activation.requestToken({});
        });

        activation.setDisplay(after.clientDisplay);
        QVERIFY(done.isFinished());
        QVERIFY(next.isFinished());
        QCOMPARE(resultOf(next), QString());
        QVERIFY(before.pump());
        QCOMPARE(before.tokens.size(), std::size_t(1));
        QVERIFY(after.pump());
        QVERIFY(after.tokens.empty());
        QVERIFY(activation.isSupported());
    }

    // ── Qt's display ───────────────────────────────────────────────────────

    // Qt reconnects: the globals of the broken connection go, the new
    // connection announces its own, and connected() comes last.
    void openRequestAcrossAReconnectFinishesAtConnected()
    {
        ActivationServer before;
        before.advertiseActivation();
        before.answerOnCommit = false;
        ActivationServer after;
        after.advertiseActivation();
        LeftProxies left;
        QtPath path;
        auto oldRegistry = std::make_unique<QtRegistry>(before.clientDisplay, path.state);
        QVERIFY(before.pump());
        PhosphorWayland::activationConnected(path.state);
        QVERIFY(PhosphorWayland::activationSupported(path.state));
        path.changes.clear();
        const QFuture<QString> open = requestOn(path.state);
        QVERIFY(before.pump());
        QCOMPARE(before.tokens.size(), std::size_t(1));
        const uint32_t oldName = path.state.managerName;
        left.take(path.state);
        wl_proxy* const oldToken = left.proxies.back();

        before.breakConnection();
        QVERIFY(!before.pump());
        PhosphorWayland::activationGlobalRemoved(path.state, oldName);
        // Qt removes the other globals of the connection too.
        PhosphorWayland::activationGlobalRemoved(path.state, oldName + 1);
        left.arm();
        QVERIFY(!open.isFinished());
        QCOMPARE(wl_proxy_get_user_data(oldToken), nullptr);

        QtRegistry newRegistry(after.clientDisplay, path.state);
        QVERIFY(after.pump());
        QVERIFY(PhosphorWayland::activationSupported(path.state));
        QVERIFY(!open.isFinished());

        PhosphorWayland::activationConnected(path.state);
        QCOMPARE(resultOf(open), QString());
        // The new connection has the global: support never changed.
        QVERIFY(path.changes.empty());

        // A new request goes to the new server.
        const QFuture<QString> next = requestOn(path.state);
        QVERIFY(after.pump());
        QCOMPARE(after.tokens.size(), std::size_t(1));
        QCOMPARE(resultOf(next), QStringLiteral("token-1"));
        QCOMPARE(before.tokens.size(), std::size_t(1));
        oldRegistry.reset();
    }

    void supportGoesAtConnectedWhenTheNewConnectionLacksIt()
    {
        ActivationServer before;
        before.advertiseActivation();
        ActivationServer after;
        LeftProxies left;
        QtPath path;
        auto oldRegistry = std::make_unique<QtRegistry>(before.clientDisplay, path.state);
        QVERIFY(before.pump());
        PhosphorWayland::activationConnected(path.state);
        path.changes.clear();
        const uint32_t oldName = path.state.managerName;
        left.take(path.state);

        before.breakConnection();
        QVERIFY(!before.pump());
        PhosphorWayland::activationGlobalRemoved(path.state, oldName);
        left.arm();
        QVERIFY(path.changes.empty());
        QtRegistry newRegistry(after.clientDisplay, path.state);
        QVERIFY(after.pump());
        QVERIFY(path.changes.empty());
        PhosphorWayland::activationConnected(path.state);
        QCOMPARE(path.changes, std::vector<bool>{false});
        oldRegistry.reset();
    }

    // The new connection has the global and the old one had none: support
    // comes at connected(), not with the global.
    void supportComesAtConnectedWhenOnlyTheNewConnectionHasIt()
    {
        ActivationServer before;
        before.advertiseSeatAndCompositor();
        ActivationServer after;
        after.advertiseActivation();
        QtPath path;
        auto oldRegistry = std::make_unique<QtRegistry>(before.clientDisplay, path.state);
        QVERIFY(before.pump());
        PhosphorWayland::activationConnected(path.state);
        QVERIFY(!PhosphorWayland::activationSupported(path.state));
        QVERIFY(path.changes.empty());

        before.breakConnection();
        QVERIFY(!before.pump());
        // Qt removes the globals of the broken connection: a wl_seat and a
        // wl_compositor.
        PhosphorWayland::activationGlobalRemoved(path.state, 1);
        PhosphorWayland::activationGlobalRemoved(path.state, 2);
        QtRegistry newRegistry(after.clientDisplay, path.state);
        QVERIFY(after.pump());
        QVERIFY(PhosphorWayland::activationSupported(path.state));
        QVERIFY(path.changes.empty());
        PhosphorWayland::activationConnected(path.state);
        QCOMPARE(path.changes, std::vector<bool>{true});
        oldRegistry.reset();
    }

    // Qt closes its connection: the requests of that connection and of the
    // connection it replaced finish with an empty token.
    void closingQtsDisplayFinishesEveryRequest()
    {
        ActivationServer before;
        before.advertiseActivation();
        before.answerOnCommit = false;
        ActivationServer after;
        after.advertiseActivation();
        after.answerOnCommit = false;
        LeftProxies left;
        QtPath path;
        auto oldRegistry = std::make_unique<QtRegistry>(before.clientDisplay, path.state);
        QVERIFY(before.pump());
        PhosphorWayland::activationConnected(path.state);
        path.changes.clear();
        const QFuture<QString> first = requestOn(path.state);
        QVERIFY(before.pump());
        const uint32_t oldName = path.state.managerName;
        left.take(path.state);
        before.breakConnection();
        QVERIFY(!before.pump());
        PhosphorWayland::activationGlobalRemoved(path.state, oldName);
        left.arm();
        auto newRegistry = std::make_unique<QtRegistry>(after.clientDisplay, path.state);
        QVERIFY(after.pump());
        const QFuture<QString> second = requestOn(path.state);
        QVERIFY(after.pump());
        QCOMPARE(after.tokens.size(), std::size_t(1));
        left.take(path.state);

        PhosphorWayland::activationDisplayClosed(path.state);
        left.arm();
        QCOMPARE(resultOf(first), QString());
        QCOMPARE(resultOf(second), QString());
        QVERIFY(!PhosphorWayland::activationSupported(path.state));
        QCOMPARE(path.changes, std::vector<bool>{false});
        // A closed connection gets no request: the server sees no destroy.
        QVERIFY(after.pump());
        QVERIFY(!after.tokens.front()->destroyed);
        newRegistry.reset();
        oldRegistry.reset();
    }

    // A global of a new connection that comes with no removal before it
    // still leaves the old connection, and sends nothing to it.
    void aGlobalOfANewConnectionLeavesTheOldOne()
    {
        ActivationServer before;
        before.advertiseActivation();
        before.answerOnCommit = false;
        ActivationServer after;
        after.advertiseActivation();
        LeftProxies left;
        QtPath path;
        auto oldRegistry = std::make_unique<QtRegistry>(before.clientDisplay, path.state);
        QVERIFY(before.pump());
        PhosphorWayland::activationConnected(path.state);
        path.changes.clear();
        const QFuture<QString> open = requestOn(path.state);
        QVERIFY(before.pump());
        left.take(path.state);

        QtRegistry newRegistry(after.clientDisplay, path.state);
        QVERIFY(after.pump());
        left.arm();
        QVERIFY(!open.isFinished());
        PhosphorWayland::activationConnected(path.state);
        QCOMPARE(resultOf(open), QString());
        QVERIFY(path.changes.empty());
        QVERIFY(before.pump());
        QVERIFY(!before.tokens.front()->destroyed);
        QCOMPARE(resultOf(requestOn(path.state)), QStringLiteral("<unfinished>"));
        QVERIFY(after.pump());
        QCOMPARE(after.tokens.size(), std::size_t(1));
        oldRegistry.reset();
    }

    void windowRequestNeedsQtsDisplay()
    {
        // requestFor() reads Qt's connection. Its proxies must not go into a
        // request on another connection.
        ActivationServer server;
        server.advertiseActivation();
        XdgActivation activation(server.clientDisplay, nullptr);
        QVERIFY(server.pump());
        QVERIFY(activation.isSupported());
        QWindow window;
        const QFuture<QString> future = activation.requestToken(&window, QStringLiteral("org.example.App"));
        QVERIFY(future.isFinished());
        QCOMPARE(resultOf(future), QString());
        QVERIFY(server.pump());
        QVERIFY(server.tokens.empty());
    }

    void windowRequestWithoutWayland()
    {
        // The offscreen platform: no Wayland connection, so nothing is known
        // of the window's surface or the last input event.
        QWindow window;
        window.resize(100, 100);
        window.show();
        const XdgActivation::TokenRequest request =
            XdgActivation::requestFor(&window, QStringLiteral("org.example.App"));
        QCOMPARE(request.appId, QStringLiteral("org.example.App"));
        QVERIFY(!request.surface);
        QVERIFY(!request.seat);
        QCOMPARE(request.serial, 0u);

        XdgActivation activation;
        QVERIFY(!activation.isSupported());
        const QFuture<QString> future = activation.requestToken(&window, QStringLiteral("org.example.App"));
        QVERIFY(future.isFinished());
        QCOMPARE(resultOf(future), QString());
    }
};

QTEST_MAIN(TestXdgActivation)
#include "test_xdgactivation.moc"
