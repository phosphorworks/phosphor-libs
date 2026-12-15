// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/DirectoryLoader.h>
#include <PhosphorFsLoader/IDirectoryLoaderSink.h>
#include <PhosphorFsLoader/MetadataPackScanStrategy.h>
#include <PhosphorFsLoader/PackPathGuard.h>
#include <PhosphorFsLoader/SchemaValidator.h>
#include <PhosphorFsLoader/WatchedDirectorySet.h>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <memory>

using namespace PhosphorFsLoader;

struct BenchPackPayload
{
    QString id;
    QString title;
    QString shaderPath;
    bool isUser = false;
};

class BenchDirSink final : public IDirectoryLoaderSink
{
public:
    std::optional<ParsedEntry> parseFile(const QString& filePath) override
    {
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::nullopt;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        if (!doc.isObject()) {
            return std::nullopt;
        }
        const QJsonObject obj = doc.object();
        ParsedEntry entry;
        entry.key = obj.value(QLatin1StringView("name")).toString();
        entry.sourcePath = filePath;
        entry.payload = obj.value(QLatin1StringView("value")).toInt();
        return entry;
    }

    void commitBatch(const QStringList&, const QList<ParsedEntry>& entries) override
    {
        lastCommittedCount = entries.size();
    }

    qsizetype lastCommittedCount = 0;
};

static QByteArray buildBenchSchema()
{
    return QByteArrayLiteral(
        "{"
        "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
        "\"type\":\"object\","
        "\"required\":[\"version\",\"name\",\"items\"],"
        "\"$defs\":{"
        "\"rect\":{"
        "\"type\":\"object\","
        "\"required\":[\"x\",\"y\",\"width\",\"height\"],"
        "\"properties\":{"
        "\"x\":{\"type\":\"number\",\"minimum\":0.0,\"maximum\":1.0},"
        "\"y\":{\"type\":\"number\",\"minimum\":0.0,\"maximum\":1.0},"
        "\"width\":{\"type\":\"number\",\"minimum\":0.01,\"maximum\":1.0},"
        "\"height\":{\"type\":\"number\",\"minimum\":0.01,\"maximum\":1.0}"
        "},"
        "\"additionalProperties\":false"
        "},"
        "\"item\":{"
        "\"type\":\"object\","
        "\"required\":[\"id\",\"label\",\"order\",\"enabled\",\"bounds\",\"tags\"],"
        "\"properties\":{"
        "\"id\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":64},"
        "\"label\":{\"type\":\"string\"},"
        "\"order\":{\"type\":\"integer\",\"minimum\":0},"
        "\"enabled\":{\"type\":\"boolean\"},"
        "\"bounds\":{\"$ref\":\"#/$defs/rect\"},"
        "\"tags\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}"
        "},"
        "\"additionalProperties\":false"
        "}"
        "},"
        "\"properties\":{"
        "\"version\":{\"type\":\"integer\",\"minimum\":1},"
        "\"name\":{\"type\":\"string\",\"minLength\":1},"
        "\"items\":{\"type\":\"array\",\"items\":{\"$ref\":\"#/$defs/item\"}}"
        "},"
        "\"additionalProperties\":false"
        "}");
}

static QJsonObject buildBenchDocument(int itemCount)
{
    QJsonArray items;
    for (int i = 0; i < itemCount; ++i) {
        QJsonObject bounds;
        bounds.insert(QLatin1StringView("x"), 0.0);
        bounds.insert(QLatin1StringView("y"), 0.0);
        bounds.insert(QLatin1StringView("width"), 0.5);
        bounds.insert(QLatin1StringView("height"), 0.5);

        QJsonArray tags;
        tags.append(QStringLiteral("alpha"));
        tags.append(QStringLiteral("beta"));

        QJsonObject item;
        item.insert(QLatin1StringView("id"), QStringLiteral("item-%1").arg(i, 4, 10, QLatin1Char('0')));
        item.insert(QLatin1StringView("label"), QStringLiteral("Entry %1").arg(i));
        item.insert(QLatin1StringView("order"), i);
        item.insert(QLatin1StringView("enabled"), (i % 2) == 0);
        item.insert(QLatin1StringView("bounds"), bounds);
        item.insert(QLatin1StringView("tags"), tags);
        items.append(item);
    }

    QJsonObject root;
    root.insert(QLatin1StringView("version"), 1);
    root.insert(QLatin1StringView("name"), QStringLiteral("bench-doc"));
    root.insert(QLatin1StringView("items"), items);
    return root;
}

class TestFsLoaderBenchmark : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_tempDir;
    QByteArray m_schemaBytes;
    std::unique_ptr<SchemaValidator> m_validator;
    QJsonObject m_mediumDoc;
    QJsonObject m_largeDoc;

    QString m_packsSysDir;
    QString m_packsUserDir;
    std::unique_ptr<MetadataPackScanStrategy<BenchPackPayload>> m_packStrategy;

    QString m_jsonDir;
    BenchDirSink m_dirSink;
    std::unique_ptr<DirectoryLoader> m_dirLoader;

    QString m_guardDir;
    QString m_existingRel;
    QString m_missingRel;

    QStringList m_candidates;
    QStringList m_alreadyRegistered;

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphorfsloader.*.debug=false\n"
                           "phosphorfsloader.*.info=false"));
        QVERIFY(m_tempDir.isValid());

        m_schemaBytes = buildBenchSchema();
        m_validator = std::make_unique<SchemaValidator>(m_schemaBytes);
        QVERIFY(m_validator->isValid());
        m_mediumDoc = buildBenchDocument(24);
        m_largeDoc = buildBenchDocument(240);
        QVERIFY(!m_validator->validate(m_mediumDoc).has_value());
        QVERIFY(!m_validator->validate(m_largeDoc).has_value());

        // Populate 64 unique metadata packs (48 system, 24 user, 8 overlapping).
        m_packsSysDir = m_tempDir.filePath(QStringLiteral("packs-sys"));
        m_packsUserDir = m_tempDir.filePath(QStringLiteral("packs-user"));
        QVERIFY(QDir().mkpath(m_packsSysDir));
        QVERIFY(QDir().mkpath(m_packsUserDir));

        auto writePack = [](const QString& root, int idx) -> bool {
            const QString id = QStringLiteral("pack-%1").arg(idx, 2, 10, QLatin1Char('0'));
            const QString dir = root + QLatin1Char('/') + id;
            if (!QDir().mkpath(dir)) {
                return false;
            }
            QFile meta(dir + QStringLiteral("/metadata.json"));
            if (!meta.open(QIODevice::WriteOnly)) {
                return false;
            }
            const QByteArray body =
                QStringLiteral("{\"id\":\"%1\",\"title\":\"Pack %1\",\"shader\":\"effect.frag\"}").arg(id).toUtf8();
            if (meta.write(body) != body.size()) {
                return false;
            }
            QFile frag(dir + QStringLiteral("/effect.frag"));
            if (!frag.open(QIODevice::WriteOnly)) {
                return false;
            }
            const QByteArray shader = QByteArrayLiteral("// shader\n");
            return frag.write(shader) == shader.size();
        };

        for (int i = 0; i < 48; ++i) {
            QVERIFY(writePack(m_packsSysDir, i));
        }
        for (int i = 40; i < 64; ++i) {
            QVERIFY(writePack(m_packsUserDir, i));
        }

        m_packStrategy = std::make_unique<MetadataPackScanStrategy<BenchPackPayload>>(
            [](const QString& subdirPath, const QJsonObject& root, bool isUser) -> std::optional<BenchPackPayload> {
                BenchPackPayload p;
                p.id = root.value(QLatin1StringView("id")).toString();
                p.title = root.value(QLatin1StringView("title")).toString();
                p.shaderPath = subdirPath + QLatin1Char('/') + root.value(QLatin1StringView("shader")).toString();
                p.isUser = isUser;
                return p;
            },
            []() { });
        m_packStrategy->setUserPath(m_packsUserDir);
        m_packStrategy->setPerEntryWatchPaths([](const BenchPackPayload& p) {
            return QStringList{p.shaderPath};
        });
        m_packStrategy->performScan({m_packsSysDir, m_packsUserDir});
        QCOMPARE(m_packStrategy->size(), 64);

        // Populate 64 JSON files for DirectoryLoader.
        m_jsonDir = m_tempDir.filePath(QStringLiteral("json-dir"));
        QVERIFY(QDir().mkpath(m_jsonDir));
        for (int i = 0; i < 64; ++i) {
            const QString name = QStringLiteral("entry-%1").arg(i, 2, 10, QLatin1Char('0'));
            QFile f(m_jsonDir + QLatin1Char('/') + name + QStringLiteral(".json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QStringLiteral("{\"name\":\"%1\",\"value\":%2}").arg(name).arg(i).toUtf8());
        }
        m_dirLoader = std::make_unique<DirectoryLoader>(m_dirSink);
        QCOMPARE(m_dirLoader->loadFromDirectory(m_jsonDir, LiveReload::Off), 64);

        // Populate PackPathGuard fixture.
        m_guardDir = m_tempDir.filePath(QStringLiteral("guard-pack"));
        QVERIFY(QDir().mkpath(m_guardDir + QStringLiteral("/shaders/passes")));
        QFile existing(m_guardDir + QStringLiteral("/shaders/passes/main.frag"));
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.write("// ok\n");
        m_existingRel = QStringLiteral("shaders/passes/main.frag");
        m_missingRel = QStringLiteral("shaders/passes/future/sub/next.frag");

        // Search-path filter inputs.
        for (int i = 0; i < 16; ++i) {
            m_alreadyRegistered.append(QStringLiteral("/opt/share/packs/dir-%1").arg(i));
        }
        for (int i = 0; i < 32; ++i) {
            m_candidates.append(QStringLiteral("/opt/share/packs/dir-%1/").arg(i));
        }
    }

    void schemaValidator_validate_medium()
    {
        qsizetype okCount = 0;
        QBENCHMARK {
            if (!m_validator->validate(m_mediumDoc).has_value()) {
                ++okCount;
            }
        }
        QVERIFY(okCount > 0);
    }

    void schemaValidator_validate_large()
    {
        qsizetype okCount = 0;
        QBENCHMARK {
            if (!m_validator->validate(m_largeDoc).has_value()) {
                ++okCount;
            }
        }
        QVERIFY(okCount > 0);
    }

    void metadataPackScan_packs_64()
    {
        qsizetype count = 0;
        QBENCHMARK {
            count += m_packStrategy->packs().size();
        }
        QVERIFY(count > 0);
    }

    void metadataPackScan_packIds_64()
    {
        qsizetype count = 0;
        QBENCHMARK {
            count += m_packStrategy->packIds().size();
        }
        QVERIFY(count > 0);
    }

    void metadataPackScan_performScan_64()
    {
        const QStringList dirs{m_packsSysDir, m_packsUserDir};
        qsizetype watchCount = 0;
        QBENCHMARK {
            watchCount += m_packStrategy->performScan(dirs).size();
        }
        QVERIFY(watchCount > 0);
    }

    void directoryLoader_entries_64()
    {
        qsizetype count = 0;
        QBENCHMARK {
            count += m_dirLoader->entries().size();
        }
        QVERIFY(count > 0);
    }

    void directoryLoader_rescan_64()
    {
        QBENCHMARK {
            m_dirLoader->rescanNow();
        }
        QCOMPARE(m_dirSink.lastCommittedCount, qsizetype(64));
    }

    void packPathGuard_resolveExisting()
    {
        qsizetype ok = 0;
        QBENCHMARK {
            if (resolveWithinDirectory(m_existingRel, m_guardDir, AbsolutePathPolicy::Reject).has_value()) {
                ++ok;
            }
        }
        QVERIFY(ok > 0);
    }

    void packPathGuard_resolveMissing()
    {
        qsizetype ok = 0;
        QBENCHMARK {
            if (resolveWithinDirectory(m_missingRel, m_guardDir, AbsolutePathPolicy::Reject).has_value()) {
                ++ok;
            }
        }
        QVERIFY(ok > 0);
    }

    void watchedDirectorySet_filterNewSearchPaths_32()
    {
        qsizetype total = 0;
        QBENCHMARK {
            total += WatchedDirectorySet::filterNewSearchPaths(m_candidates, m_alreadyRegistered).size();
        }
        QVERIFY(total > 0);
    }
};

QTEST_MAIN(TestFsLoaderBenchmark)
#include "test_fsloader_benchmark.moc"
