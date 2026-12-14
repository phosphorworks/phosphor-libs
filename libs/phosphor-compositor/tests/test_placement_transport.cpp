// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/DBusPlacementTransport.h>
#include <PhosphorCompositor/IPlacementTransport.h>

#include <PhosphorProtocol/ServiceConstants.h>

#include <QCoreApplication>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusVariant>
#include <QMetaObject>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QScopeGuard>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QVariant>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <utility>

using namespace PhosphorCompositor;

namespace TestPlacementTransportSupport {

/// Minimal in-process mock implementing IPlacementTransport with queued
/// signal-before-reply delivery to verify the transport contract.
class MockQueuedTransport final : public QObject, public IPlacementTransport
{
    Q_OBJECT

public:
    using Handler =
        std::function<TransportReply(const QString& interface, const QString& method, const QVariantList& args)>;

    explicit MockQueuedTransport(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    void setHandler(Handler h)
    {
        m_handler = std::move(h);
    }

    /// Emit a simulated runtime signal queued on the event loop so signals
    /// emitted during a call land before the call's reply.
    void emitQueuedSignal(const QString& signalName, const QString& payload)
    {
        QMetaObject::invokeMethod(
            this,
            [this, signalName, payload]() {
                Q_EMIT signalDispatched(signalName, payload);
            },
            Qt::QueuedConnection);
    }

    void callAsync(QObject* context, const QString& interface, const QString& method, const QVariantList& args,
                   ReplyCallback onReply, int /*timeoutMs*/ = -1) override
    {
        TransportReply reply;
        if (m_handler) {
            reply = m_handler(interface, method, args);
        }
        QPointer<QObject> guard(context);
        const bool hasContext = (context != nullptr);
        QMetaObject::invokeMethod(
            this,
            [guard, hasContext, onReply = std::move(onReply), reply = std::move(reply)]() {
                if (hasContext && guard.isNull()) {
                    return;
                }
                if (onReply) {
                    onReply(reply);
                }
            },
            Qt::QueuedConnection);
    }

    void callFireAndForget(QObject* /*context*/, const QString& interface, const QString& method,
                           const QVariantList& args, const QString& /*logContext*/ = {}) override
    {
        fireAndForgetLog.append(interface + QLatin1Char('.') + method);
        Q_UNUSED(args)
    }

    void sendOneWay(const QString& interface, const QString& method, const QVariantList& args = {}) override
    {
        oneWayLog.append(interface + QLatin1Char('.') + method);
        Q_UNUSED(args)
    }

    bool connectSignal(const QString& /*interface*/, const QString& /*signalName*/, QObject* receiver,
                       const char* slot) override
    {
        return connect(this, SIGNAL(signalDispatched(QString, QString)), receiver, slot);
    }

    void disconnectSignal(const QString& /*interface*/, const QString& /*signalName*/, QObject* receiver,
                          const char* slot) override
    {
        disconnect(this, SIGNAL(signalDispatched(QString, QString)), receiver, slot);
    }

    void loadSettingAsync(QObject* context, const QString& name, std::function<void(const QVariant&)> onValue) override
    {
        callAsync(context, QStringLiteral("Settings"), QStringLiteral("getSetting"), {name},
                  [onValue = std::move(onValue)](const TransportReply& r) {
                      if (r.ok && r.count() > 0 && onValue) {
                          onValue(r.values.at(0));
                      }
                  });
    }

    QStringList fireAndForgetLog;
    QStringList oneWayLog;

Q_SIGNALS:
    void signalDispatched(const QString& signalName, const QString& payload);

private:
    Handler m_handler;
};

class SignalRecorder final : public QObject
{
    Q_OBJECT

public:
    QStringList* events = nullptr;

public Q_SLOTS:
    void onSignal(const QString& name, const QString& payload)
    {
        if (events) {
            events->append(QStringLiteral("signal:") + name + QLatin1Char(':') + payload);
        }
    }

    void onSingleString(const QString& payload)
    {
        if (events) {
            events->append(QStringLiteral("dbusSignal:") + payload);
        }
    }
};

class DummyScrollingAdaptor final : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.phosphor_works.Placement.Scrolling")
    Q_PROPERTY(QStringList managedScreens READ managedScreens)

public:
    explicit DummyScrollingAdaptor(QObject* parent)
        : QDBusAbstractAdaptor(parent)
    {
    }

    QStringList managedScreens() const
    {
        return {QStringLiteral("DP-1"), QStringLiteral("HDMI-A-1")};
    }

    int fireAndForgetCount = 0;

public Q_SLOTS:
    QString echo(const QString& value)
    {
        return value;
    }

    QVariantMap echoMap()
    {
        return {{QStringLiteral("low"), 10}, {QStringLiteral("extent"), 640}};
    }

    void recordNote(const QString& /*note*/)
    {
        ++fireAndForgetCount;
    }

    void triggerNotice(const QString& payload)
    {
        Q_EMIT noticeEmitted(payload);
    }

Q_SIGNALS:
    void noticeEmitted(const QString& payload);
};

class DummySettingsAdaptor final : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.phosphor_works.Placement.Settings")

public:
    explicit DummySettingsAdaptor(QObject* parent)
        : QDBusAbstractAdaptor(parent)
    {
    }

public Q_SLOTS:
    QDBusVariant getSetting(const QString& name)
    {
        return QDBusVariant(QVariant(name + QStringLiteral(":42")));
    }
};

} // namespace TestPlacementTransportSupport

using TestPlacementTransportSupport::DummyScrollingAdaptor;
using TestPlacementTransportSupport::DummySettingsAdaptor;
using TestPlacementTransportSupport::MockQueuedTransport;
using TestPlacementTransportSupport::SignalRecorder;

class TestPlacementTransport : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void signalsArriveBeforeReplyAndNeverReenterSynchronously()
    {
        MockQueuedTransport transport;
        QStringList events;

        SignalRecorder recorder;
        recorder.events = &events;
        QVERIFY(transport.connectSignal(QStringLiteral("WindowDrag"), QStringLiteral("dragStateChanged"), &recorder,
                                        SLOT(onSignal(QString, QString))));

        transport.setHandler([&](const QString&, const QString& method, const QVariantList&) {
            transport.emitQueuedSignal(QStringLiteral("windowSnapped"), method);
            TransportReply reply;
            reply.ok = true;
            reply.values = {100, 200, 800, 600, true};
            return reply;
        });

        QObject ctx;
        bool replyReceived = false;
        TransportReply capturedReply;
        transport.callAsync(&ctx, QStringLiteral("WindowDrag"), QStringLiteral("endDrag"), {},
                            [&](const TransportReply& reply) {
                                replyReceived = true;
                                capturedReply = reply;
                                events.append(QStringLiteral("reply:endDrag"));
                            });

        QVERIFY(events.isEmpty());
        events.append(QStringLiteral("afterCall"));

        QCoreApplication::processEvents();

        QVERIFY(replyReceived);
        QVERIFY(capturedReply.ok);
        QCOMPARE(capturedReply.count(), 5);
        QCOMPARE(capturedReply.argAt<int>(0), 100);
        QCOMPARE(capturedReply.argAt<int>(1), 200);
        QCOMPARE(capturedReply.argAt<int>(2), 800);
        QCOMPARE(capturedReply.argAt<int>(3), 600);
        QCOMPARE(capturedReply.argAt<bool>(4), true);
        QCOMPARE(events,
                 QStringList({QStringLiteral("afterCall"), QStringLiteral("signal:windowSnapped:endDrag"),
                              QStringLiteral("reply:endDrag")}));
    }

    void destroyedContextSuppressesCallback()
    {
        MockQueuedTransport transport;
        transport.setHandler([](const QString&, const QString&, const QVariantList&) {
            TransportReply reply;
            reply.ok = true;
            reply.values = {true};
            return reply;
        });

        bool called = false;
        auto ctx = std::make_unique<QObject>();
        transport.callAsync(ctx.get(), QStringLiteral("WindowTracking"), QStringLiteral("queryWindowFloating"),
                            {QStringLiteral("w1")}, [&](const TransportReply&) {
                                called = true;
                            });
        ctx.reset();

        QCoreApplication::processEvents();
        QVERIFY(!called);
    }

    void loadSettingAsyncExtractsValue()
    {
        MockQueuedTransport transport;
        transport.setHandler([](const QString&, const QString&, const QVariantList& args) {
            TransportReply reply;
            reply.ok = true;
            reply.values = {QVariant(args.value(0).toString() + QStringLiteral("=ok"))};
            return reply;
        });

        QString received;
        QObject ctx;
        transport.loadSettingAsync(&ctx, QStringLiteral("animationDuration"), [&](const QVariant& v) {
            received = v.toString();
        });
        QCoreApplication::processEvents();
        QCOMPARE(received, QStringLiteral("animationDuration=ok"));
    }

    void unwrappedAtArgAtFallbacksAndGetPropertyAsyncValidateArity()
    {
        MockQueuedTransport transport;

        TransportReply sample;
        sample.ok = true;
        sample.values = {QVariant(QStringList{QStringLiteral("DP-1"), QStringLiteral("DP-2")}), QVariant(),
                         QVariant(QStringLiteral("not-an-int"))};
        QCOMPARE(sample.unwrappedAt(-1), QVariant());
        QCOMPARE(sample.unwrappedAt(3), QVariant());
        QCOMPARE(sample.unwrappedAt(0).typeId(), QMetaType::QStringList);
        QCOMPARE(sample.argAt<QStringList>(0), QStringList({QStringLiteral("DP-1"), QStringLiteral("DP-2")}));
        QCOMPARE(sample.argAt<int>(1, -1), -1);
        QCOMPARE(sample.argAt<int>(2, -7), -7);
        QCOMPARE(sample.argAt<int>(99, -9), -9);

        TransportReply dbusWrapped;
        dbusWrapped.ok = true;
        dbusWrapped.values = {QVariant::fromValue(QDBusVariant(QStringLiteral("unwrapped"))),
                              QVariant::fromValue(QDBusVariant())};
        QCOMPARE(dbusWrapped.unwrappedAt(0).toString(), QStringLiteral("unwrapped"));
        QCOMPARE(dbusWrapped.argAt<QString>(0), QStringLiteral("unwrapped"));
        QCOMPARE(dbusWrapped.argAt<int>(1, -5), -5);

        QString seenIface;
        QString seenMethod;
        QVariantList seenArgs;
        transport.setHandler([&](const QString& iface, const QString& method, const QVariantList& args) {
            seenIface = iface;
            seenMethod = method;
            seenArgs = args;
            TransportReply reply;
            reply.ok = true;
            reply.values = {QVariant(QStringList{QStringLiteral("HDMI-A-1")})};
            return reply;
        });

        QObject ctx;
        QStringList screens;
        bool propOk = false;
        transport.getPropertyAsync(&ctx, QStringLiteral("org.phosphor_works.Placement.Tiling"),
                                   QStringLiteral("managedScreens"), [&](const TransportReply& reply) {
                                       propOk = reply.ok;
                                       screens = reply.argAt<QStringList>(0);
                                   });
        QCoreApplication::processEvents();
        QCOMPARE(seenIface, QStringLiteral("org.freedesktop.DBus.Properties"));
        QCOMPARE(seenMethod, QStringLiteral("Get"));
        QCOMPARE(
            seenArgs,
            QVariantList({QStringLiteral("org.phosphor_works.Placement.Tiling"), QStringLiteral("managedScreens")}));
        QVERIFY(propOk);
        QCOMPARE(screens, QStringList({QStringLiteral("HDMI-A-1")}));

        transport.setHandler([](const QString&, const QString&, const QVariantList&) {
            TransportReply reply;
            reply.ok = true;
            return reply;
        });
        bool emptyOk = true;
        QString emptyErr;
        transport.getPropertyAsync(&ctx, QStringLiteral("org.phosphor_works.Placement.Tiling"),
                                   QStringLiteral("activeLayouts"), [&](const TransportReply& reply) {
                                       emptyOk = reply.ok;
                                       emptyErr = reply.errorMessage;
                                   });
        QCoreApplication::processEvents();
        QVERIFY(!emptyOk);
        QVERIFY(!emptyErr.isEmpty());
    }

    void errorNameDetectsUnknownMethod()
    {
        TransportReply okReply;
        okReply.ok = true;
        okReply.errorName = QStringLiteral("org.freedesktop.DBus.Error.UnknownMethod");
        QVERIFY(!okReply.isUnknownMethod());

        TransportReply otherErr;
        otherErr.ok = false;
        otherErr.errorName = QStringLiteral("org.freedesktop.DBus.Error.ServiceUnknown");
        QVERIFY(!otherErr.isUnknownMethod());

        TransportReply unknownMethod;
        unknownMethod.ok = false;
        unknownMethod.errorName = QStringLiteral("org.freedesktop.DBus.Error.UnknownMethod");
        QVERIFY(unknownMethod.isUnknownMethod());
    }

    void dbusTransportEndToEndAndLifetimeSafety()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected() || !bus.interface()) {
            QSKIP("Isolated session D-Bus is not connected");
        }
        if (bus.interface()->isServiceRegistered(PhosphorProtocol::Service::Name)) {
            QSKIP("Placement service is already registered on this session bus");
        }

        QObject dummyTarget;
        auto* scrollingAdaptor = new DummyScrollingAdaptor(&dummyTarget);
        new DummySettingsAdaptor(&dummyTarget);

        QVERIFY(bus.registerService(PhosphorProtocol::Service::Name));
        const auto serviceCleanup = qScopeGuard([&bus]() {
            bus.unregisterService(PhosphorProtocol::Service::Name);
        });
        QVERIFY(bus.registerObject(PhosphorProtocol::Service::ObjectPath, &dummyTarget));
        const auto objectCleanup = qScopeGuard([&bus]() {
            bus.unregisterObject(PhosphorProtocol::Service::ObjectPath);
        });

        QObject ctx;
        DBusPlacementTransport transport(&ctx);

        // 1. Valid method round trip and QDBusArgument QVariantMap demarshalling.
        bool okDone = false;
        TransportReply okReply;
        transport.callAsync(&ctx, PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("echo"),
                            {QStringLiteral("hello")}, [&](const TransportReply& reply) {
                                okDone = true;
                                okReply = reply;
                            });
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return okDone;
            },
            5000));
        QVERIFY(okReply.ok);
        QCOMPARE(okReply.count(), 1);
        QCOMPARE(okReply.argAt<QString>(0), QStringLiteral("hello"));

        bool mapDone = false;
        TransportReply mapReply;
        transport.callAsync(&ctx, PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("echoMap"), {},
                            [&](const TransportReply& reply) {
                                mapDone = true;
                                mapReply = reply;
                            });
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return mapDone;
            },
            5000));
        QVERIFY(mapReply.ok);
        const QVariantMap decodedMap = mapReply.argAt<QVariantMap>(0);
        QCOMPARE(decodedMap.value(QStringLiteral("low")).toInt(), 10);
        QCOMPARE(decodedMap.value(QStringLiteral("extent")).toInt(), 640);

        // 2. Nonexistent method yields UnknownMethod.
        bool errDone = false;
        TransportReply errReply;
        transport.callAsync(&ctx, PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("noSuchMethod"), {},
                            [&](const TransportReply& reply) {
                                errDone = true;
                                errReply = reply;
                            });
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return errDone;
            },
            5000));
        QVERIFY(!errReply.ok);
        QVERIFY(errReply.isUnknownMethod());
        QCOMPARE(errReply.errorName, QStringLiteral("org.freedesktop.DBus.Error.UnknownMethod"));
        QVERIFY(!errReply.errorMessage.isEmpty());

        // 3. getPropertyAsync over real D-Bus unwraps QDBusVariant.
        bool propDone = false;
        TransportReply propReply;
        transport.getPropertyAsync(&ctx, PhosphorProtocol::Service::Interface::Scrolling,
                                   QStringLiteral("managedScreens"), [&](const TransportReply& reply) {
                                       propDone = true;
                                       propReply = reply;
                                   });
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return propDone;
            },
            5000));
        QVERIFY(propReply.ok);
        QCOMPARE(propReply.argAt<QStringList>(0), QStringList({QStringLiteral("DP-1"), QStringLiteral("HDMI-A-1")}));

        // 4. loadSettingAsync over real D-Bus and safe empty callback no-op.
        bool settingDone = false;
        QString settingVal;
        transport.loadSettingAsync(&ctx, QStringLiteral("gapSize"), [&](const QVariant& v) {
            settingDone = true;
            settingVal = v.toString();
        });
        transport.loadSettingAsync(&ctx, QStringLiteral("ignoredEmpty"), {});
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return settingDone;
            },
            5000));
        QCOMPARE(settingVal, QStringLiteral("gapSize:42"));

        // 5. connectSignal and disconnectSignal over real D-Bus.
        QStringList signalEvents;
        SignalRecorder recorder;
        recorder.events = &signalEvents;
        QVERIFY(transport.connectSignal(PhosphorProtocol::Service::Interface::Scrolling,
                                        QStringLiteral("noticeEmitted"), &recorder, SLOT(onSingleString(QString))));
        transport.sendOneWay(PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("triggerNotice"),
                             {QStringLiteral("first")});
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return signalEvents.size() == 1;
            },
            5000));
        QCOMPARE(signalEvents.at(0), QStringLiteral("dbusSignal:first"));
        transport.disconnectSignal(PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("noticeEmitted"),
                                   &recorder, SLOT(onSingleString(QString)));

        // 6. Unowned transport (owner == nullptr, context == nullptr) delivers
        //    callAsync, callFireAndForget, and loadSettingAsync without null-receiver failure.
        DBusPlacementTransport unownedTransport;
        bool unownedDone = false;
        QString unownedEcho;
        unownedTransport.callAsync(nullptr, PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("echo"),
                                   {QStringLiteral("unowned")}, [&](const TransportReply& reply) {
                                       unownedDone = true;
                                       unownedEcho = reply.argAt<QString>(0);
                                   });
        unownedTransport.callFireAndForget(nullptr, PhosphorProtocol::Service::Interface::Scrolling,
                                           QStringLiteral("recordNote"), {QStringLiteral("ping")},
                                           QStringLiteral("unowned-note"));
        bool unownedSettingDone = false;
        QString unownedSetting;
        unownedTransport.loadSettingAsync(nullptr, QStringLiteral("borderWidth"), [&](const QVariant& v) {
            unownedSettingDone = true;
            unownedSetting = v.toString();
        });
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return unownedDone && unownedSettingDone && scrollingAdaptor->fireAndForgetCount == 1;
            },
            5000));
        QCOMPARE(unownedEcho, QStringLiteral("unowned"));
        QCOMPARE(unownedSetting, QStringLiteral("borderWidth:42"));

        // 7. Destroyed context suppresses real D-Bus callback, and destroyed owner
        //    safely drops calls with context == nullptr.
        auto tempCtx = std::make_unique<QObject>();
        bool deadCtxCalled = false;
        transport.callAsync(tempCtx.get(), PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("echo"),
                            {QStringLiteral("dropped")}, [&](const TransportReply&) {
                                deadCtxCalled = true;
                            });
        tempCtx.reset();

        auto tempOwner = std::make_unique<QObject>();
        DBusPlacementTransport deadOwnerTransport(tempOwner.get());
        tempOwner.reset();
        bool deadOwnerCalled = false;
        deadOwnerTransport.callAsync(nullptr, PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("echo"),
                                     {QStringLiteral("dropped")}, [&](const TransportReply&) {
                                         deadOwnerCalled = true;
                                     });
        deadOwnerTransport.callFireAndForget(nullptr, PhosphorProtocol::Service::Interface::Scrolling,
                                             QStringLiteral("recordNote"), {QStringLiteral("dropped")});

        // Drive one real round trip on the live transport to ensure any stray
        // replies for the destroyed context/owner have already settled.
        bool fenceDone = false;
        transport.callAsync(&ctx, PhosphorProtocol::Service::Interface::Scrolling, QStringLiteral("echo"),
                            {QStringLiteral("fence")}, [&](const TransportReply&) {
                                fenceDone = true;
                            });
        QVERIFY(QTest::qWaitFor(
            [&]() {
                return fenceDone;
            },
            5000));
        QVERIFY(!deadCtxCalled);
        QVERIFY(!deadOwnerCalled);
        QCOMPARE(scrollingAdaptor->fireAndForgetCount, 1);
    }
};

QTEST_GUILESS_MAIN(TestPlacementTransport)
#include "test_placement_transport.moc"
