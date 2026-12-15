// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorScripting/LuauEngine.h>
#include <PhosphorScripting/LuauWatchdog.h>

#include <QTest>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <atomic>
#include <memory>

using PhosphorScripting::LuauEngine;
using PhosphorScripting::LuauWatchdog;

namespace {

const QByteArray BenchModule = QByteArrayLiteral(
    "return {\n"
    "  name = 'bench-layout',\n"
    "  version = 1,\n"
    "  noop = function(x)\n"
    "    return x\n"
    "  end,\n"
    "  tile = function(params)\n"
    "    local out = {}\n"
    "    local w = params.bounds.width\n"
    "    local h = params.bounds.height\n"
    "    local items = params.windows\n"
    "    local n = #items\n"
    "    for i = 1, n do\n"
    "      local win = items[i]\n"
    "      out[i] = {\n"
    "        id = win.id,\n"
    "        x = (i - 1) * 10,\n"
    "        y = 0,\n"
    "        width = w,\n"
    "        height = h,\n"
    "      }\n"
    "    end\n"
    "    return out\n"
    "  end,\n"
    "}\n");

QVariantMap makeTileParams(int count)
{
    QVariantList windows;
    windows.reserve(count);
    for (int i = 0; i < count; ++i) {
        QVariantMap win;
        win.insert(QStringLiteral("id"), QStringLiteral("win-%1").arg(i));
        win.insert(QStringLiteral("x"), i * 100);
        win.insert(QStringLiteral("y"), 0);
        win.insert(QStringLiteral("width"), 800);
        win.insert(QStringLiteral("height"), 600);
        windows.append(win);
    }
    QVariantMap bounds;
    bounds.insert(QStringLiteral("x"), 0);
    bounds.insert(QStringLiteral("y"), 0);
    bounds.insert(QStringLiteral("width"), 3840);
    bounds.insert(QStringLiteral("height"), 2160);

    QVariantMap params;
    params.insert(QStringLiteral("bounds"), bounds);
    params.insert(QStringLiteral("windows"), windows);
    params.insert(QStringLiteral("gap"), 8);
    params.insert(QStringLiteral("masterRatio"), 0.55);
    return params;
}

} // namespace

class TestScriptingBenchmark : public QObject
{
    Q_OBJECT

private:
    std::shared_ptr<LuauWatchdog> m_watchdog;
    std::unique_ptr<LuauEngine> m_engine;
    int m_module = -1;
    QVariantList m_tileArgs;

private Q_SLOTS:
    void initTestCase()
    {
        m_watchdog = std::make_shared<LuauWatchdog>();
        m_engine = std::make_unique<LuauEngine>(m_watchdog);
        QString error;
        QVERIFY2(m_engine->init(&error), qPrintable(error));
        m_engine->sandbox();
        m_module = m_engine->loadModule(QStringLiteral("bench"), BenchModule, &error);
        QVERIFY2(m_module >= 0, qPrintable(error));
        m_tileArgs = {makeTileParams(16)};
    }

    void cleanupTestCase()
    {
        m_engine.reset();
        m_watchdog.reset();
    }

    void callModule_marshalRoundTrip_16windows()
    {
        const QString fn = QStringLiteral("tile");
        qint64 totalRects = 0;
        QBENCHMARK {
            const auto out = m_engine->callModule(m_module, fn, m_tileArgs, 0);
            totalRects += out.result.toList().size();
        }
        QVERIFY(totalRects > 0);
    }

    void callModule_withWatchdog_50ms()
    {
        const QString fn = QStringLiteral("noop");
        const QVariantList args = {QVariant(42)};
        qint64 sum = 0;
        QBENCHMARK {
            const auto out = m_engine->callModule(m_module, fn, args, 50);
            sum += out.result.toLongLong();
        }
        QVERIFY(sum > 0);
    }

    void moduleField_and_hasFunction()
    {
        const QString fieldKey = QStringLiteral("name");
        const QString fnKey = QStringLiteral("tile");
        qint64 hits = 0;
        QBENCHMARK {
            if (m_engine->hasFunction(m_module, fnKey)) {
                hits += m_engine->moduleField(m_module, fieldKey).toString().size();
            }
        }
        QVERIFY(hits > 0);
    }

    void watchdog_armDisarm_8engines_64ops()
    {
        LuauWatchdog wd;
        std::array<int, 8> keys{};
        for (int& k : keys) {
            wd.registerFlag(&k, std::make_shared<std::atomic<bool>>(false));
        }
        QBENCHMARK {
            for (int i = 0; i < 64; ++i) {
                const void* key = &keys[static_cast<std::size_t>(i & 7)];
                wd.arm(key, 50);
                wd.disarm(key);
            }
        }
        for (int& k : keys) {
            wd.unregister(&k);
        }
    }
};

QTEST_GUILESS_MAIN(TestScriptingBenchmark)
#include "test_scripting_benchmark.moc"
