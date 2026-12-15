// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalSocket>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <memory>
#include <vector>

using namespace PhosphorIpc;
using PhosphorIpcTests::RouterFixture;

namespace {

// Target with 20 public Q_INVOKABLE methods (models a realistic shell/daemon target).
class BenchTarget : public QObject
{
    Q_OBJECT
public:
    explicit BenchTarget(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    Q_INVOKABLE int fn01(int a) const
    {
        return a + 1;
    }
    Q_INVOKABLE int fn02(int a) const
    {
        return a + 2;
    }
    Q_INVOKABLE int fn03(int a) const
    {
        return a + 3;
    }
    Q_INVOKABLE int fn04(int a) const
    {
        return a + 4;
    }
    Q_INVOKABLE int fn05(int a) const
    {
        return a + 5;
    }
    Q_INVOKABLE int fn06(int a) const
    {
        return a + 6;
    }
    Q_INVOKABLE int fn07(int a) const
    {
        return a + 7;
    }
    Q_INVOKABLE int fn08(int a) const
    {
        return a + 8;
    }
    Q_INVOKABLE int fn09(int a) const
    {
        return a + 9;
    }
    Q_INVOKABLE int fn10(int a) const
    {
        return a + 10;
    }
    Q_INVOKABLE int fn11(int a) const
    {
        return a + 11;
    }
    Q_INVOKABLE int fn12(int a) const
    {
        return a + 12;
    }
    Q_INVOKABLE int fn13(int a) const
    {
        return a + 13;
    }
    Q_INVOKABLE int fn14(int a) const
    {
        return a + 14;
    }
    Q_INVOKABLE int fn15(int a) const
    {
        return a + 15;
    }
    Q_INVOKABLE int fn16(int a) const
    {
        return a + 16;
    }
    Q_INVOKABLE int fn17(int a) const
    {
        return a + 17;
    }
    Q_INVOKABLE int fn18(int a) const
    {
        return a + 18;
    }
    Q_INVOKABLE int fn19(int a) const
    {
        return a + 19;
    }
    Q_INVOKABLE int add(int a, int b) const
    {
        return a + b;
    }

Q_SIGNALS:
    void stateChanged(const QJsonObject& state);
    void unusedSignal();
};

QVariantMap makeNestedPayload(int count)
{
    QVariantList items;
    items.reserve(count);
    for (int i = 0; i < count; ++i) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), QStringLiteral("win-%1").arg(i));
        item.insert(QStringLiteral("x"), i * 100);
        item.insert(QStringLiteral("y"), 0);
        item.insert(QStringLiteral("width"), 800);
        item.insert(QStringLiteral("height"), 600);
        item.insert(QStringLiteral("active"), (i == 0));
        item.insert(QStringLiteral("opacity"), 0.95);
        items.append(item);
    }
    QVariantMap root;
    root.insert(QStringLiteral("screen"), QStringLiteral("DP-1"));
    root.insert(QStringLiteral("windows"), items);
    return root;
}

} // namespace

class TestPhosphorIpcBenchmark : public QObject
{
    Q_OBJECT

private:
    RouterFixture m_fixture;
    BenchTarget m_target;
    QVariant m_nestedPayload;
    QJsonArray m_eventArgs;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_fixture.valid());
        QVERIFY(m_fixture.router.registerTarget(QStringLiteral("bench"), &m_target));
        QVERIFY(m_fixture.router.start(m_fixture.sockPath));
        m_nestedPayload = makeNestedPayload(16);
        m_eventArgs = QJsonArray{variantToJson(m_nestedPayload)};
    }

    void cleanupTestCase()
    {
        m_fixture.router.stop();
    }

    void router_invoke_20methods()
    {
        const QString targetName = QStringLiteral("bench");
        const QString fnName = QStringLiteral("add");
        const QVariantList args = {QVariant(17), QVariant(25)};
        qint64 sum = 0;
        QBENCHMARK {
            IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::InvokeFailed;
            const QVariant r = m_fixture.router.invoke(targetName, fnName, args, &outcome);
            sum += r.toInt();
        }
        QVERIFY(sum > 0);
    }

    void protocol_variantToJson_nested16()
    {
        qint64 count = 0;
        QBENCHMARK {
            const QJsonValue v = variantToJson(m_nestedPayload);
            count += v.toObject().size();
        }
        QVERIFY(count > 0);
    }

    void router_broadcastEvent_16subs()
    {
        std::vector<std::unique_ptr<QLocalSocket>> clients;
        clients.reserve(16);
        for (int i = 0; i < 16; ++i) {
            auto sock = std::make_unique<QLocalSocket>();
            sock->connectToServer(m_fixture.sockPath);
            QVERIFY(sock->waitForConnected(2000));
            const QByteArray sub = writeLine(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("subscribe")},
                {QStringLiteral("id"), i + 1},
                {QStringLiteral("target"), QStringLiteral("bench")},
                {QStringLiteral("signal"), QStringLiteral("stateChanged")},
            });
            sock->write(sub);
            sock->flush();
            clients.push_back(std::move(sock));
        }
        QTRY_VERIFY(m_fixture.router.hasSubscribers(QStringLiteral("bench"), QStringLiteral("stateChanged")));
        for (auto& sock : clients) {
            QTRY_VERIFY(sock->canReadLine());
            sock->readAll();
        }

        const QString targetName = QStringLiteral("bench");
        const QString sigName = QStringLiteral("stateChanged");
        QBENCHMARK {
            m_fixture.router.broadcastEvent(targetName, sigName, m_eventArgs);
            QCoreApplication::processEvents();
            for (auto& sock : clients) {
                sock->readAll();
            }
        }

        for (auto& sock : clients) {
            sock->abort();
        }
        QCoreApplication::processEvents();
    }

    void client_call_roundtrip_16()
    {
        IpcClient client;
        QSignalSpy connected(&client, &IpcClient::connected);
        QVERIFY(client.connectToServer(m_fixture.sockPath));
        QTRY_VERIFY(!connected.isEmpty());

        const QString targetName = QStringLiteral("bench");
        const QString fnName = QStringLiteral("add");
        const QJsonArray args{19, 23};
        qint64 total = 0;
        QBENCHMARK {
            int done = 0;
            for (int i = 0; i < 16; ++i) {
                client.call(targetName, fnName, args, [&done, &total](const IpcReply& reply) {
                    total += reply.result.toInt();
                    ++done;
                });
            }
            while (done < 16) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
        }
        QVERIFY(total > 0);
        client.close();
        QCoreApplication::processEvents();
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcBenchmark)
#include "test_phosphor_ipc_benchmark.moc"
