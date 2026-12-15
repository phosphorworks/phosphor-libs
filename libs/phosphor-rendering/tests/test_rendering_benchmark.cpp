// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRendering/ShaderEffect.h>
#include <PhosphorRendering/ShaderPass.h>
#include <PhosphorRendering/ZoneUniformExtension.h>
#include <PhosphorShaders/CustomParamsKey.h>

#include <QColor>
#include <QTest>
#include <QVariantMap>
#include <QVector>

#include <rhi/qrhi.h>

#include <memory>

namespace {

const char* kBenchVert = R"(#version 450
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texCoord;
layout(location = 0) out vec2 vTexCoord;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
};
void main() {
    vTexCoord = texCoord;
    gl_Position = qt_Matrix * vec4(position, 0.0, 1.0);
}
)";

const char* kBenchFrag = R"(#version 450
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float iTime;
    float iTimeDelta;
    int iFrame;
};
void main() {
    fragColor = vec4(vTexCoord, iTime, qt_Opacity);
}
)";

struct NullRhiFixture
{
    std::unique_ptr<QRhi> rhi;
    std::unique_ptr<QRhiTexture> colorTex;
    std::unique_ptr<QRhiRenderPassDescriptor> rpDesc;
    std::unique_ptr<QRhiTextureRenderTarget> rt;

    bool init(const QSize& size = QSize(128, 64))
    {
        QRhiNullInitParams params;
        rhi.reset(QRhi::create(QRhi::Null, &params));
        if (!rhi) {
            return false;
        }
        colorTex.reset(rhi->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget));
        if (!colorTex->create()) {
            return false;
        }
        rt.reset(rhi->newTextureRenderTarget({colorTex.get()}));
        rpDesc.reset(rt->newCompatibleRenderPassDescriptor());
        rt->setRenderPassDescriptor(rpDesc.get());
        return rt->create();
    }
};

QVariantMap makeTypicalParams(float delta)
{
    QVariantMap m;
    for (int i = 0; i < 8; ++i) {
        m.insert(PhosphorShaders::CustomParams::slotKey(i), 0.25f + 0.05f * static_cast<float>(i) + delta);
    }
    m.insert(PhosphorShaders::CustomColors::colorKey(0), QStringLiteral("#3B82F6"));
    m.insert(PhosphorShaders::CustomColors::colorKey(1), QStringLiteral("#A855F7"));
    return m;
}

QVariantMap makeFullParams(float delta)
{
    QVariantMap m;
    for (int i = 0; i < PhosphorShaders::CustomParams::kFlatSlotCount; ++i) {
        m.insert(PhosphorShaders::CustomParams::slotKey(i), 0.1f + 0.01f * static_cast<float>(i) + delta);
    }
    for (int i = 0; i < PhosphorShaders::CustomColors::kColorCount; ++i) {
        m.insert(PhosphorShaders::CustomColors::colorKey(i), QColor::fromRgb(20 + i * 10, 60 + i * 8, 120 + i * 5));
    }
    return m;
}

QVector<float> makeSpectrum(int bars, float offset)
{
    QVector<float> v;
    v.reserve(bars);
    for (int i = 0; i < bars; ++i) {
        const float raw = static_cast<float>(i) / static_cast<float>(bars) + offset;
        v.append(raw);
    }
    return v;
}

QVector<PhosphorRendering::ZoneData> makeZones(int count, int highlightedIndex)
{
    QVector<PhosphorRendering::ZoneData> zones;
    zones.reserve(count);
    for (int i = 0; i < count; ++i) {
        PhosphorRendering::ZoneData z;
        z.rect = QRectF(i * 120.0, 40.0, 110.0, 600.0);
        z.fillColor = QColor(40 + i * 10, 80, 160, 180);
        z.borderColor = QColor(120, 180, 255, 255);
        z.borderRadius = 12.0f;
        z.borderWidth = 2.0f;
        z.isHighlighted = (i == highlightedIndex);
        z.zoneNumber = i + 1;
        zones.append(z);
    }
    return zones;
}

} // namespace

class TestRenderingBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void benchSetShaderParamsTypical()
    {
        PhosphorRendering::ShaderEffect effect;
        const QVariantMap pA = makeTypicalParams(0.0f);
        const QVariantMap pB = makeTypicalParams(0.01f);
        bool toggle = false;
        QBENCHMARK {
            effect.setShaderParams(toggle ? pA : pB);
            toggle = !toggle;
        }
        QCOMPARE(effect.customColorAt(0), QColor(QStringLiteral("#3B82F6")));
    }

    void benchSetShaderParamsFull()
    {
        PhosphorRendering::ShaderEffect effect;
        const QVariantMap pA = makeFullParams(0.0f);
        const QVariantMap pB = makeFullParams(0.01f);
        bool toggle = false;
        QBENCHMARK {
            effect.setShaderParams(toggle ? pA : pB);
            toggle = !toggle;
        }
        QCOMPARE(effect.customColorAt(15), QColor::fromRgb(20 + 15 * 10, 60 + 15 * 8, 120 + 15 * 5));
    }

    void benchSetShaderParamsIrrelevantKeyChurn()
    {
        PhosphorRendering::ShaderEffect effect;
        QVariantMap pA;
        pA.insert(QStringLiteral("metaId"), 1);
        pA.insert(QStringLiteral("presetName"), QStringLiteral("alpha"));
        pA.insert(QStringLiteral("author"), QStringLiteral("team"));
        pA.insert(QStringLiteral("version"), 3);
        QVariantMap pB = pA;
        pB.insert(QStringLiteral("metaId"), 2);
        bool toggle = false;
        QBENCHMARK {
            effect.setShaderParams(toggle ? pA : pB);
            toggle = !toggle;
        }
        QVERIFY(effect.shaderParams().contains(QStringLiteral("metaId")));
    }

    void benchSetAudioSpectrumChanged64()
    {
        PhosphorRendering::ShaderEffect effect;
        const QVector<float> sA = makeSpectrum(64, 0.0f);
        const QVector<float> sB = makeSpectrum(64, 0.05f);
        bool toggle = false;
        QBENCHMARK {
            effect.setAudioSpectrum(toggle ? sA : sB);
            toggle = !toggle;
        }
        QCOMPARE(effect.audioSpectrumVariant().value<QVector<float>>().size(), 64);
    }

    void benchSetAudioSpectrumUnchanged256()
    {
        PhosphorRendering::ShaderEffect effect;
        QVector<float> clamped(256, 1.0f);
        QVector<float> unclamped(256, 1.5f);
        effect.setAudioSpectrum(clamped);
        QBENCHMARK {
            effect.setAudioSpectrum(unclamped);
        }
        QCOMPARE(effect.audioSpectrumVariant().value<QVector<float>>().size(), 256);
    }

    void benchShaderPassAudioUpload256()
    {
        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(128, 64)));

        PhosphorRendering::ShaderPass pass;
        pass.setVertexShaderSource(QString::fromLatin1(kBenchVert));
        pass.setFragmentShaderSource(QString::fromLatin1(kBenchFrag));
        const QVector<float> sA = makeSpectrum(256, 0.0f);
        const QVector<float> sB = makeSpectrum(256, 0.05f);

        // Warm up initial texture resize + pipeline bake outside QBENCHMARK.
        pass.setAudioSpectrum(sA);
        QRhiCommandBuffer* cb = nullptr;
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 128, 64), 1.0f);
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);
        QVERIFY(pass.isReadyToRender());

        bool toggle = false;
        bool framesOk = true;
        QBENCHMARK {
            pass.setAudioSpectrum(toggle ? sA : sB);
            toggle = !toggle;
            QRhiCommandBuffer* frameCb = nullptr;
            if (fx.rhi->beginOffscreenFrame(&frameCb) != QRhi::FrameOpSuccess || !frameCb) {
                framesOk = false;
            } else {
                pass.prepare(fx.rhi.get(), frameCb, fx.rt.get(), QRectF(0, 0, 128, 64), 1.0f);
                if (fx.rhi->endOffscreenFrame() != QRhi::FrameOpSuccess) {
                    framesOk = false;
                }
            }
        }
        QVERIFY(framesOk);
        QVERIFY(pass.isReadyToRender());
        pass.releaseResources();
    }

    void benchShaderPassSteadyBufferPaths()
    {
        PhosphorRendering::ShaderPass pass;
        const QStringList paths = {
            QStringLiteral("/shaders/pass0.frag"),
            QStringLiteral("/shaders/pass1.frag"),
            QStringLiteral("/shaders/pass2.frag"),
            QStringLiteral("/shaders/pass3.frag"),
        };
        pass.setBufferShaderPaths(paths);
        QBENCHMARK {
            pass.setBufferShaderPaths(paths);
        }
        QVERIFY(!pass.isReadyToRender());
    }

    void benchZoneUniformExtensionUpdate8()
    {
        PhosphorRendering::ZoneUniformExtension ext;
        const auto zA = makeZones(8, 0);
        const auto zB = makeZones(8, 1);
        bool toggle = false;
        QBENCHMARK {
            ext.updateFromZones(toggle ? zA : zB);
            toggle = !toggle;
        }
        QVERIFY(ext.isDirty());
    }

    void benchZoneUniformExtensionUnchanged8()
    {
        PhosphorRendering::ZoneUniformExtension ext;
        const auto zones = makeZones(8, 2);
        ext.updateFromZones(zones);
        ext.clearDirty();
        QBENCHMARK {
            ext.updateFromZones(zones);
        }
        QVERIFY(!ext.isDirty());
    }
};

QTEST_MAIN(TestRenderingBenchmark)
#include "test_rendering_benchmark.moc"
