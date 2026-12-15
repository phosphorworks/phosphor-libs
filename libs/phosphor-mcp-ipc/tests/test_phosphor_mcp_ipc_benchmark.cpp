// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorMcpIpc/McpIpcManifest.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTest>

#include <utility>

using namespace PhosphorMcpIpc;

namespace {

QByteArray makeManifestJson(int toolCount)
{
    QJsonArray tools;
    for (int i = 0; i < toolCount; ++i) {
        QJsonObject tool;
        tool.insert(QLatin1StringView("call"), QStringLiteral("pane.action_%1").arg(i));
        tool.insert(QLatin1StringView("name"), QStringLiteral("pane_action_%1").arg(i));
        tool.insert(QLatin1StringView("title"), QStringLiteral("Pane Action %1").arg(i));
        tool.insert(QLatin1StringView("description"), QStringLiteral("Run pane action %1 on the target.").arg(i));
        if ((i % 3) != 0) {
            tool.insert(QLatin1StringView("params"),
                        QJsonArray{QStringLiteral("pane"), QStringLiteral("direction"), QStringLiteral("count")});
        }
        QJsonObject annotations;
        annotations.insert(QLatin1StringView("readOnly"), (i % 2) == 0);
        annotations.insert(QLatin1StringView("destructive"), false);
        annotations.insert(QLatin1StringView("idempotent"), (i % 2) == 0);
        annotations.insert(QLatin1StringView("openWorld"), false);
        tool.insert(QLatin1StringView("annotations"), annotations);
        tools.append(tool);
    }
    QJsonObject root;
    root.insert(QLatin1StringView("tools"), tools);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

McpIpcManifest makeManifest(int toolCount)
{
    McpIpcManifest manifest;
    manifest.tools.reserve(toolCount);
    for (int i = 0; i < toolCount; ++i) {
        McpIpcManifestTool tool;
        tool.target = QStringLiteral("pane");
        tool.method = QStringLiteral("action_%1").arg(i);
        tool.name = QStringLiteral("pane_action_%1").arg(i);
        tool.title = QStringLiteral("Pane Action %1").arg(i);
        tool.description = QStringLiteral("Run pane action %1 on the target.").arg(i);
        if ((i % 3) != 0) {
            tool.params = QStringList{QStringLiteral("pane"), QStringLiteral("direction"), QStringLiteral("count")};
        }
        tool.readOnly = (i % 2) == 0;
        manifest.tools.append(std::move(tool));
    }
    return manifest;
}

} // namespace

class McpIpcBenchmarkTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void manifestParseBurst()
    {
        const QByteArray json = makeManifestJson(24);
        QBENCHMARK {
            qsizetype totalTools = 0;
            QString error;
            for (int i = 0; i < 500; ++i) {
                const auto parsed = McpIpcManifest::parse(json, &error);
                totalTools += parsed ? parsed->tools.size() : 0;
            }
            QCOMPARE(totalTools, 12000);
        }
    }

    void manifestProblemSmallBurst()
    {
        const McpIpcManifest manifest = makeManifest(24);
        QBENCHMARK {
            int okCount = 0;
            for (int i = 0; i < 5000; ++i) {
                okCount += manifest.problem().isEmpty() ? 1 : 0;
            }
            QCOMPARE(okCount, 5000);
        }
    }

    void manifestProblemLargeBurst()
    {
        const McpIpcManifest manifest = makeManifest(64);
        QBENCHMARK {
            int okCount = 0;
            for (int i = 0; i < 1000; ++i) {
                okCount += manifest.problem().isEmpty() ? 1 : 0;
            }
            QCOMPARE(okCount, 1000);
        }
    }
};

QTEST_GUILESS_MAIN(McpIpcBenchmarkTest)
#include "test_phosphor_mcp_ipc_benchmark.moc"
