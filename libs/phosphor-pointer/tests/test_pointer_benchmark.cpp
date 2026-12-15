// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPointer/PointerFrameState.h>
#include <PhosphorPointer/PointerHistory.h>
#include <PhosphorPointer/PointerShaderContract.h>
#include <PhosphorPointer/PointerShaderEffect.h>
#include <PhosphorPointer/PointerShaderRegistry.h>
#include <PhosphorPointer/PointerUniformExtension.h>

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QRectF>
#include <QtTest/QtTest>

#include <cmath>

using namespace PhosphorPointerShaders;

namespace {

PointerHistory makeFullTrailHistory(qint64& outNowMs)
{
    PointerHistory history;
    history.setTrailSeconds(0.9);
    history.setSeedGenerator(42);
    qint64 t = 1000;
    for (int i = 0; i < PointerHistory::kCapacity + 8; ++i) {
        const double angle = static_cast<double>(i) * 0.2;
        const QPointF pos(500.0 + 200.0 * std::cos(angle), 400.0 + 150.0 * std::sin(angle * 2.0));
        history.notePointer(pos, t);
        t += 30;
    }
    history.noteButtons(Qt::LeftButton, Qt::NoButton, QPointF(650.0, 420.0), t - 60);
    history.noteButtons(Qt::NoButton, Qt::LeftButton, QPointF(660.0, 425.0), t - 30);
    outNowMs = t;
    return history;
}

PointerShaderEffect makeSampleEffect()
{
    QJsonArray params;
    for (int i = 0; i < 12; ++i) {
        QJsonObject p;
        p[QLatin1String("id")] = QStringLiteral("param%1").arg(i);
        p[QLatin1String("type")] = (i % 4 == 0) ? QStringLiteral("color") : QStringLiteral("float");
        p[QLatin1String("default")] = (i % 4 == 0) ? QJsonValue(QStringLiteral("#ff4080")) : QJsonValue(0.5);
        params.append(p);
    }
    QJsonArray textures;
    for (int i = 0; i < 3; ++i) {
        QJsonObject tex;
        tex[QLatin1String("path")] = QStringLiteral("tex%1.png").arg(i);
        tex[QLatin1String("wrap")] = QStringLiteral("clamp");
        textures.append(tex);
    }
    QJsonObject root;
    root[QLatin1String("id")] = QStringLiteral("bench_trail");
    root[QLatin1String("name")] = QStringLiteral("Bench Trail");
    root[QLatin1String("fragmentShader")] = QStringLiteral("effect.frag");
    root[QLatin1String("parameters")] = params;
    root[QLatin1String("textures")] = textures;
    return PointerShaderEffect::fromJson(root, QString(), false);
}

} // namespace

class TestPointerBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    void notePointer_1000HzStream()
    {
        PointerHistory history;
        history.setTrailSeconds(0.9);
        qint64 t = 1000;
        double x = 100.0;
        QBENCHMARK {
            // Simulate 32 events at 1 kHz (mix of sub-pixel drifts, in-interval refreshes, and appends).
            for (int i = 0; i < 32; ++i) {
                x += (i % 3 == 0) ? 0.2 : 3.5;
                t += 1;
                history.notePointer(QPointF(x, 250.0 + (i & 7)), t);
            }
        }
        QVERIFY(history.isLive(t, 0.9));
    }

    void frameState_steadyBetweenEvents()
    {
        qint64 nowMs = 0;
        const PointerHistory history = makeFullTrailHistory(nowMs);
        double sink = 0.0;
        qint64 frameMs = nowMs;
        QBENCHMARK {
            frameMs += 8;
            const PointerFrameState s = history.frameState(frameMs, 2.0);
            sink += s.filteredSpeed + static_cast<double>(s.trailCount);
        }
        QVERIFY(sink > 0.0);
    }

    void frameState_afterEachMove()
    {
        qint64 nowMs = 0;
        PointerHistory history = makeFullTrailHistory(nowMs);
        double sink = 0.0;
        double x = 700.0;
        QBENCHMARK {
            nowMs += 30;
            x += 12.0;
            history.notePointer(QPointF(x, 420.0), nowMs);
            const PointerFrameState s = history.frameState(nowMs, 2.0);
            sink += s.filteredSpeed + static_cast<double>(s.trailCount);
        }
        QVERIFY(sink > 0.0);
    }

    void damageRect_fullTrail()
    {
        qint64 nowMs = 0;
        const PointerHistory history = makeFullTrailHistory(nowMs);
        double sink = 0.0;
        QBENCHMARK {
            const QRectF r = history.damageRect(64.0, nowMs, 0.9);
            sink += r.width() + r.height();
        }
        QVERIFY(sink > 0.0);
    }

    void uniformExtension_apply_fullTrail()
    {
        qint64 nowMs = 0;
        const PointerHistory history = makeFullTrailHistory(nowMs);
        PointerFrameState state = history.frameState(nowMs, 2.0);
        PointerUniformExtension ext;
        ext.setReachLogicalPx(48.0);
        int sink = 0;
        QBENCHMARK {
            state.idleSeconds += 0.008;
            ext.apply(state);
            sink += int(ext.isDirty());
            ext.clearDirty();
        }
        QVERIFY(sink > 0);
    }

    void uniformExtension_apply_shortTrailUnchanged()
    {
        PointerHistory history;
        history.setTrailSeconds(0.9);
        history.notePointer(QPointF(100.0, 100.0), 1000);
        history.notePointer(QPointF(120.0, 110.0), 1030);
        const PointerFrameState state = history.frameState(1030, 1.5);
        PointerUniformExtension ext;
        ext.setReachLogicalPx(32.0);
        ext.apply(state);
        ext.clearDirty();
        int sink = 0;
        QBENCHMARK {
            ext.apply(state);
            sink += int(!ext.isDirty());
        }
        QVERIFY(sink > 0);
    }

    void translatePointerParams_12params3textures()
    {
        const PointerShaderEffect effect = makeSampleEffect();
        QVariantMap friendly;
        friendly.insert(QStringLiteral("param0"), QColor(Qt::cyan));
        friendly.insert(QStringLiteral("param1"), 0.75);
        friendly.insert(QStringLiteral("param5"), 1.25);
        friendly.insert(QStringLiteral("uTexture1"), QStringLiteral("textures/custom_spark.png"));
        friendly.insert(QStringLiteral("uTexture1_wrap"), QStringLiteral("repeat"));
        qsizetype sink = 0;
        QBENCHMARK {
            sink += PointerShaderRegistry::translatePointerParams(effect, friendly).size();
        }
        QVERIFY(sink > 0);
    }
};

QTEST_MAIN(TestPointerBenchmark)
#include "test_pointer_benchmark.moc"
