// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRegistry/AbiStamp.h>
#include <PhosphorRegistry/IFactoryBase.h>
#include <PhosphorRegistry/PathKeyedOverrides.h>
#include <PhosphorRegistry/Registry.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVersionNumber>
#include <QtTest/QtTest>

#include <memory>

using namespace PhosphorRegistry;

class BenchFactory final : public IFactoryBase
{
public:
    explicit BenchFactory(QString id, int weight = 1)
        : m_id(std::move(id))
        , m_weight(weight)
    {
    }
    QString id() const override
    {
        return m_id;
    }
    QString displayName() const override
    {
        return m_id;
    }
    int weight() const
    {
        return m_weight;
    }

private:
    QString m_id;
    int m_weight = 1;
};

struct BenchPayload
{
    int value = 0;
    QString label;

    bool operator==(const BenchPayload& other) const = default;
};

class TestRegistryBenchmark : public QObject
{
    Q_OBJECT

private:
    Registry<BenchFactory> m_registry;
    QStringList m_regIds;
    PathKeyedOverrides<BenchPayload> m_overrides;
    PathKeyedOverrides<BenchPayload> m_overridesCopy;
    PathKeyedOverrides<BenchPayload> m_emptyOverrides;
    QStringList m_overrideKeys;
    QJsonObject m_abiMeta;
    QList<RepositoryVersion> m_stamp;
    QList<RepositoryVersion> m_loaded;

private Q_SLOTS:
    void initTestCase()
    {
        for (int i = 0; i < 32; ++i) {
            const QString id = QStringLiteral("factory.%1").arg(i, 2, 10, QLatin1Char('0'));
            m_regIds.append(id);
            m_registry.registerFactory(std::make_shared<BenchFactory>(id, i + 1),
                                       (i % 2 == 0) ? QStringLiteral("owner-a") : QStringLiteral("owner-b"));
        }

        for (int i = 0; i < 16; ++i) {
            const QString key = QStringLiteral("window.group%1.leaf").arg(i);
            m_overrideKeys.append(key);
            const BenchPayload payload{i * 10, key};
            m_overrides.setOverride(key, payload);
            m_overridesCopy.setOverride(key, payload);
        }

        QJsonArray abiArr;
        abiArr.append(QStringLiteral("PhosphorLibs 0.4"));
        abiArr.append(QStringLiteral("PhosphorEngineLibs 0.2"));
        abiArr.append(QStringLiteral("PhosphorShellLibs 0.1"));
        m_abiMeta.insert(QLatin1String(AbiStampKey), abiArr);

        m_stamp = {
            {QStringLiteral("PhosphorLibs"), QVersionNumber(0, 4), QString()},
            {QStringLiteral("PhosphorEngineLibs"), QVersionNumber(0, 2), QString()},
            {QStringLiteral("PhosphorShellLibs"), QVersionNumber(0, 1), QString()},
        };
        m_loaded = {
            {QStringLiteral("PhosphorLibs"), QVersionNumber(0, 4), QStringLiteral("/usr/lib/libPhosphorRegistry.so")},
            {QStringLiteral("PhosphorEngineLibs"), QVersionNumber(0, 2),
             QStringLiteral("/usr/lib/libPhosphorEngine.so")},
            {QStringLiteral("PhosphorShellLibs"), QVersionNumber(0, 1), QStringLiteral("/usr/lib/libPhosphorShell.so")},
            {QStringLiteral("PhosphorComponents"), QVersionNumber(0, 1),
             QStringLiteral("/usr/lib/libPhosphorComponents.so")},
        };
    }

    void registry_factoryHit_32()
    {
        const QString target = m_regIds.at(17);
        qint64 sink = 0;
        QBENCHMARK {
            const auto f = m_registry.factory(target);
            sink += f ? f->weight() : 0;
        }
        QVERIFY(sink > 0);
    }

    void registry_factoryMiss_32()
    {
        const QString missing = QStringLiteral("factory.missing");
        qint64 sink = 0;
        QBENCHMARK {
            const auto f = m_registry.factory(missing);
            sink += f ? 1 : 0;
        }
        QCOMPARE(sink, 0);
    }

    void registry_forEach_32()
    {
        qint64 sink = 0;
        QBENCHMARK {
            m_registry.forEach([&sink](const std::shared_ptr<BenchFactory>& f) {
                sink += f->weight();
            });
        }
        QVERIFY(sink > 0);
    }

    void registry_ids_32()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QList<QString> list = m_registry.ids();
            sink += list.size();
        }
        QVERIFY(sink > 0);
    }

    void registry_unregisterByOwner_32()
    {
        QList<std::shared_ptr<BenchFactory>> factories;
        factories.reserve(32);
        for (int i = 0; i < 32; ++i) {
            factories.append(std::make_shared<BenchFactory>(m_regIds.at(i), i + 1));
        }
        const QString ownerA = QStringLiteral("owner-a");
        const QString ownerB = QStringLiteral("owner-b");
        qint64 sink = 0;
        QBENCHMARK {
            Registry<BenchFactory> reg;
            for (int i = 0; i < 32; ++i) {
                reg.registerFactory(factories.at(i), (i % 2 == 0) ? ownerA : ownerB);
            }
            sink += reg.unregisterByOwner(ownerA);
        }
        QVERIFY(sink > 0);
    }

    void pathKeyedOverrides_findHit_16()
    {
        const QString key = m_overrideKeys.at(9);
        qint64 sink = 0;
        QBENCHMARK {
            const BenchPayload* p = m_overrides.findOverride(key);
            sink += p ? p->value : 0;
        }
        QVERIFY(sink > 0);
    }

    void pathKeyedOverrides_findEmpty()
    {
        const QString key = m_overrideKeys.at(0);
        qint64 sink = 0;
        QBENCHMARK {
            const BenchPayload* p = m_emptyOverrides.findOverride(key);
            sink += p ? 1 : 0;
        }
        QCOMPARE(sink, 0);
    }

    void pathKeyedOverrides_forEachInOrder_16()
    {
        qint64 sink = 0;
        QBENCHMARK {
            m_overrides.forEachInOrder([&sink](const QString& key, const BenchPayload& p) {
                sink += key.size() + p.value;
            });
        }
        QVERIFY(sink > 0);
    }

    void pathKeyedOverrides_sameOverrides_16()
    {
        qint64 sink = 0;
        QBENCHMARK {
            sink += m_overrides.sameOverrides(m_overridesCopy) ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }

    void abiStamp_parseValid()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const auto parsed = parseAbiStamp(m_abiMeta);
            sink += parsed ? parsed->size() : 0;
        }
        QVERIFY(sink > 0);
    }

    void abiStamp_abiMismatch_clean()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QString err = abiMismatch(m_stamp, m_loaded);
            sink += err.isEmpty() ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }
};

QTEST_GUILESS_MAIN(TestRegistryBenchmark)
#include "test_registry_benchmark.moc"
