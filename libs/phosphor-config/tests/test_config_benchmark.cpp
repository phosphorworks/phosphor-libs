// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/JsonBackend.h>
#include <PhosphorConfig/Schema.h>
#include <PhosphorConfig/Store.h>

#include <QColor>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cstdint>
#include <vector>

using namespace PhosphorConfig;

namespace {

struct KeyRef
{
    QString group;
    QString key;
    int kind = 0; // 0=int, 1=bool, 2=double, 3=string, 4=color
};

Schema buildRepresentativeSchema(std::vector<KeyRef>& outKeys)
{
    Schema s;
    s.version = 1;
    const QStringList groups = {
        QStringLiteral("General"),
        QStringLiteral("Appearance"),
        QStringLiteral("Appearance.Colors"),
        QStringLiteral("Appearance.Borders"),
        QStringLiteral("Layout.Behavior.Snapping"),
        QStringLiteral("Layout.Behavior.Tiling"),
        QStringLiteral("Layout.Gaps.Inner"),
        QStringLiteral("Layout.Gaps.Outer"),
        QStringLiteral("Input.Shortcuts.Global"),
        QStringLiteral("Overlay.Animation.Timing"),
    };
    outKeys.clear();
    outKeys.reserve(static_cast<size_t>(groups.size()) * 20U);

    for (int g = 0; g < groups.size(); ++g) {
        QVector<KeyDef> defs;
        defs.reserve(20);
        for (int k = 0; k < 20; ++k) {
            const QString keyName = QStringLiteral("Setting%1").arg(k);
            const int kind = k % 5;
            switch (kind) {
            case 0:
                defs.append(KeyDef{keyName, 100 + k, QMetaType::Int, {}, clampInt(0, 10000)});
                break;
            case 1:
                defs.append(KeyDef{keyName, (k % 2) == 0, QMetaType::Bool});
                break;
            case 2:
                defs.append(KeyDef{keyName, 1.5 + k * 0.25, QMetaType::Double, {}, clampDouble(0.0, 100.0)});
                break;
            case 3:
                defs.append(KeyDef{keyName, QStringLiteral("default-%1-%2").arg(g).arg(k), QMetaType::QString});
                break;
            case 4:
                defs.append(KeyDef{keyName, QColor(0x33, 0x66, 0x99, 0xFF), QMetaType::QColor});
                break;
            }
            outKeys.push_back(KeyRef{groups.at(g), keyName, kind});
        }
        s.groups.insert(groups.at(g), std::move(defs));
    }
    return s;
}

void seedHalfValues(Store& store, const std::vector<KeyRef>& keys)
{
    for (size_t i = 0; i < keys.size(); i += 2) {
        const KeyRef& ref = keys[i];
        switch (ref.kind) {
        case 0:
            store.write(ref.group, ref.key, 420);
            break;
        case 1:
            store.write(ref.group, ref.key, true);
            break;
        case 2:
            store.write(ref.group, ref.key, 42.5);
            break;
        case 3:
            store.write(ref.group, ref.key, QStringLiteral("custom-value"));
            break;
        case 4:
            store.write(ref.group, ref.key, QColor(0xAA, 0xBB, 0xCC, 0xFF));
            break;
        }
    }
}

} // namespace

class TestConfigBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void benchmarkTypedReads_200Keys()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::vector<KeyRef> keys;
        Schema schema = buildRepresentativeSchema(keys);
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, std::move(schema));
        seedHalfValues(store, keys);

        uint64_t sink = 0;
        QBENCHMARK {
            for (const KeyRef& ref : keys) {
                switch (ref.kind) {
                case 0:
                    sink += static_cast<uint64_t>(store.read<int>(ref.group, ref.key));
                    break;
                case 1:
                    sink += store.read<bool>(ref.group, ref.key) ? 1ULL : 0ULL;
                    break;
                case 2:
                    sink += static_cast<uint64_t>(store.read<double>(ref.group, ref.key));
                    break;
                case 3:
                    sink += static_cast<uint64_t>(store.read<QString>(ref.group, ref.key).size());
                    break;
                case 4:
                    sink += static_cast<uint64_t>(store.read<QColor>(ref.group, ref.key).red());
                    break;
                }
            }
        }
        QVERIFY(sink > 0U);
    }

    void benchmarkReadVariant_200Keys()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::vector<KeyRef> keys;
        Schema schema = buildRepresentativeSchema(keys);
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, std::move(schema));
        seedHalfValues(store, keys);

        int validCount = 0;
        QBENCHMARK {
            validCount = 0;
            for (const KeyRef& ref : keys) {
                if (store.readVariant(ref.group, ref.key).isValid()) {
                    ++validCount;
                }
            }
        }
        QCOMPARE(validCount, 200);
    }

    void benchmarkWriteChurn_200Keys()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::vector<KeyRef> keys;
        Schema schema = buildRepresentativeSchema(keys);
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, std::move(schema));
        seedHalfValues(store, keys);

        int toggle = 0;
        QBENCHMARK {
            ++toggle;
            for (size_t i = 0; i < keys.size(); ++i) {
                const KeyRef& ref = keys[i];
                if (ref.kind == 0) {
                    store.write(ref.group, ref.key, (toggle & 1) ? 500 : 100 + static_cast<int>(i % 20));
                } else if (ref.kind == 1) {
                    store.write(ref.group, ref.key, (toggle & 1) != 0);
                } else if (ref.kind == 2) {
                    store.write(ref.group, ref.key, (toggle & 1) ? 55.5 : 12.25);
                }
            }
        }
        QVERIFY(toggle > 0);
        QCOMPARE(store.read<int>(keys[0].group, keys[0].key), (toggle & 1) ? 500 : 100);
    }

    void benchmarkHasExplicitValue_200Keys()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::vector<KeyRef> keys;
        Schema schema = buildRepresentativeSchema(keys);
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, std::move(schema));
        seedHalfValues(store, keys);

        int explicitCount = 0;
        QBENCHMARK {
            explicitCount = 0;
            for (const KeyRef& ref : keys) {
                if (store.hasExplicitValue(ref.group, ref.key)) {
                    ++explicitCount;
                }
            }
        }
        QVERIFY(explicitCount > 0);
    }

    void benchmarkExportToJson_200Keys()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::vector<KeyRef> keys;
        Schema schema = buildRepresentativeSchema(keys);
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, std::move(schema));
        seedHalfValues(store, keys);

        QJsonObject exported;
        QBENCHMARK {
            exported = store.exportToJson();
        }
        QCOMPARE(exported.size(), 11); // 10 groups + _version
    }

    void benchmarkHandleReads_200Keys()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        std::vector<KeyRef> keys;
        Schema schema = buildRepresentativeSchema(keys);
        JsonBackend backend(tmp.filePath(QStringLiteral("config.json")));
        Store store(&backend, std::move(schema));
        seedHalfValues(store, keys);

        std::vector<KeyHandle> handles;
        handles.reserve(keys.size());
        for (const KeyRef& ref : keys) {
            handles.push_back(store.keyHandle(ref.group, ref.key));
        }

        uint64_t sink = 0;
        QBENCHMARK {
            for (size_t i = 0; i < keys.size(); ++i) {
                switch (keys[i].kind) {
                case 0:
                    sink += static_cast<uint64_t>(store.read<int>(handles[i]));
                    break;
                case 1:
                    sink += store.read<bool>(handles[i]) ? 1ULL : 0ULL;
                    break;
                case 2:
                    sink += static_cast<uint64_t>(store.read<double>(handles[i]));
                    break;
                case 3:
                    sink += static_cast<uint64_t>(store.read<QString>(handles[i]).size());
                    break;
                case 4:
                    sink += static_cast<uint64_t>(store.read<QColor>(handles[i]).red());
                    break;
                }
            }
        }
        QVERIFY(sink > 0U);
    }
};

QTEST_GUILESS_MAIN(TestConfigBenchmark)
#include "test_config_benchmark.moc"
