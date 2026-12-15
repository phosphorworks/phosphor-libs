// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "mcptesthelpers.h"

#include <PhosphorMcp/McpCall.h>
#include <PhosphorMcp/McpProtocol.h>
#include <PhosphorMcp/McpResult.h>
#include <PhosphorMcp/McpServer.h>
#include <PhosphorMcp/McpTool.h>
#include <PhosphorMcp/McpTransport.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QString>
#include <QTest>

#include <array>
#include <cerrno>

#include <unistd.h>

using namespace PhosphorMcp;
using namespace PhosphorMcpTests;

namespace {

QJsonObject buildNestedResultObject()
{
    QJsonArray items;
    for (int i = 0; i < 16; ++i) {
        items.append(QJsonObject{
            {QLatin1StringView("id"), i},
            {QLatin1StringView("label"), QStringLiteral("item-%1").arg(i)},
            {QLatin1StringView("weight"), double(i) * 0.25},
            {QLatin1StringView("active"), (i & 1) == 0},
        });
    }
    return QJsonObject{
        {QLatin1StringView("status"), QStringLiteral("ok")},
        {QLatin1StringView("count"), 16},
        {QLatin1StringView("items"), items},
    };
}

} // namespace

class TestPhosphorMcpBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void tool_isValidName_16()
    {
        const std::array<QString, 16> names = {
            QStringLiteral("alpha.tool_1"),
            QStringLiteral("beta-tool.2"),
            QStringLiteral("gamma_tool_3"),
            QStringLiteral("delta.4"),
            QStringLiteral("epsilon-5"),
            QStringLiteral("zeta_6"),
            QStringLiteral("eta.7"),
            QStringLiteral("theta-8"),
            QStringLiteral("a"),
            QStringLiteral("tool_with_a_fairly_long_identifier_name_0123456789"),
            QStringLiteral("invalid space"),
            QStringLiteral("invalid/slash"),
            QStringLiteral("invalid\nnewline"),
            QString(),
            QString(128, QLatin1Char('x')),
            QString(129, QLatin1Char('x')),
        };
        int validCount = 0;
        QBENCHMARK {
            int count = 0;
            for (const QString& name : names) {
                if (McpTool::isValidName(name)) {
                    ++count;
                }
            }
            validCount = count;
        }
        QCOMPARE(validCount, 11);
    }

    void transport_pipelined_128lines()
    {
        Peer peer;
        QVERIFY(peer.isValid());
        McpTransport transport(peer.serverFd(), peer.serverFd());
        QVERIFY(transport.open());

        int received = 0;
        connect(&transport, &McpTransport::lineReceived, this, [&received](const QByteArray&) {
            ++received;
        });

        // Build a 128-line burst (~16 KiB) so one read chunk feeds all lines.
        QByteArray burst;
        const QByteArray singleLine =
            R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"echo","arguments":{"text":"payload-0123456789abcdef"}}})"
            "\n";
        burst.reserve(singleLine.size() * 128);
        for (int i = 0; i < 128; ++i) {
            burst.append(singleLine);
        }

        QBENCHMARK {
            received = 0;
            QVERIFY(peer.sendRaw(burst));
            QDeadlineTimer deadline(5000);
            while (received < 128 && !deadline.hasExpired()) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            QCOMPARE(received, 128);
        }
        QCOMPARE(received, 128);
        transport.close();
    }

    void server_toolsCall_structured_16()
    {
        Peer peer;
        QVERIFY(peer.isValid());
        McpServer server;
        server.setServerInfo(QStringLiteral("bench-server"), QStringLiteral("1.0.0"));

        const QJsonObject payload = buildNestedResultObject();
        McpTool tool(QStringLiteral("inspect"));
        tool.setInputSchema(QJsonObject{
            {QLatin1StringView("type"), QStringLiteral("object")},
            {QLatin1StringView("properties"),
             QJsonObject{
                 {QLatin1StringView("index"), QJsonObject{{QLatin1StringView("type"), QStringLiteral("integer")}}}}},
            {QLatin1StringView("required"), QJsonArray{QStringLiteral("index")}},
            {QLatin1StringView("additionalProperties"), false},
        });
        QVERIFY(server.addTool(tool, [&payload](McpCall call) {
            call.finish(McpResult::structured(payload));
        }));
        QVERIFY(server.start(peer.serverFd(), peer.serverFd()));

        // Pre-build 16 pipelined tools/call requests with integer ids.
        QByteArray batch;
        for (int i = 0; i < 16; ++i) {
            const QJsonObject req{
                {QLatin1StringView("jsonrpc"), QStringLiteral("2.0")},
                {QLatin1StringView("id"), i + 1},
                {QLatin1StringView("method"), QStringLiteral("tools/call")},
                {QLatin1StringView("params"),
                 QJsonObject{
                     {QLatin1StringView("name"), QStringLiteral("inspect")},
                     {QLatin1StringView("arguments"), QJsonObject{{QLatin1StringView("index"), i}}},
                     {QLatin1StringView("_meta"),
                      QJsonObject{
                          {MetaProtocolVersion, ProtocolVersion},
                          {MetaClientCapabilities, QJsonObject()},
                      }},
                 }},
            };
            batch.append(QJsonDocument(req).toJson(QJsonDocument::Compact));
            batch.append('\n');
        }

        int totalReplies = 0;
        QByteArray replyBuf;
        QBENCHMARK {
            QVERIFY(peer.sendRaw(batch));
            int count = 0;
            replyBuf.truncate(0);
            QDeadlineTimer deadline(5000);
            while (count < 16 && !deadline.hasExpired()) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                char chunk[16384];
                const ssize_t got = ::read(peer.clientFd(), chunk, sizeof(chunk));
                if (got > 0) {
                    replyBuf.append(chunk, got);
                    for (ssize_t k = 0; k < got; ++k) {
                        if (chunk[k] == '\n') {
                            ++count;
                        }
                    }
                } else if (got == 0) {
                    QFAIL("Unexpected EOF while reading benchmark replies");
                } else if (errno != EAGAIN && errno != EINTR) {
                    QFAIL("Unexpected read error while reading benchmark replies");
                }
            }
            QCOMPARE(count, 16);
            totalReplies = count;
        }
        QCOMPARE(totalReplies, 16);
        QVERIFY(replyBuf.contains("\"result\":"));
        QVERIFY(!replyBuf.contains("\"error\":"));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorMcpBenchmark)

#include "test_phosphor_mcp_benchmark.moc"
