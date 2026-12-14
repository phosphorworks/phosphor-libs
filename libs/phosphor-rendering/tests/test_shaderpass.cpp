// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRendering/ShaderCompiler.h>
#include <PhosphorRendering/ShaderPass.h>
#include <PhosphorShaders/BaseUniformProfile.h>
#include <PhosphorShaders/IUniformExtension.h>

#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>

#include <rhi/qrhi.h>

#include <memory>

namespace {

const char* kSimpleVert = R"(#version 450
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

const char* kSimpleFrag = R"(#version 450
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

const char* kBufferFrag = R"(#version 450
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;
layout(binding = 2) uniform sampler2D iChannel0;
void main() {
    fragColor = texture(iChannel0, vTexCoord);
}
)";

class DummyExtension final : public PhosphorShaders::IUniformExtension
{
public:
    int extensionSize() const override
    {
        return 16;
    }
    void write(char* dst, int offset) const override
    {
        auto* f = reinterpret_cast<float*>(dst + offset);
        f[0] = m_val;
        f[1] = 0.0f;
        f[2] = 0.0f;
        f[3] = 1.0f;
        ++m_writes;
    }
    bool isDirty() const override
    {
        return m_dirty;
    }
    void clearDirty() override
    {
        m_dirty = false;
    }

    void setVal(float v)
    {
        m_val = v;
        m_dirty = true;
    }
    int writes() const
    {
        return m_writes;
    }

private:
    float m_val = 1.0f;
    bool m_dirty = true;
    mutable int m_writes = 0;
};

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

} // namespace

class TestShaderPass : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void normalizeHelpers()
    {
        using PhosphorRendering::ShaderPass;
        QCOMPARE(ShaderPass::normalizeWrapMode(QStringLiteral("repeat")), QStringLiteral("repeat"));
        QCOMPARE(ShaderPass::normalizeWrapMode(QStringLiteral("mirror")), QStringLiteral("mirror"));
        QCOMPARE(ShaderPass::normalizeWrapMode(QStringLiteral("clamp")), QStringLiteral("clamp"));
        QCOMPARE(ShaderPass::normalizeWrapMode(QStringLiteral("bogus")), QStringLiteral("clamp"));

        QCOMPARE(ShaderPass::normalizeFilterMode(QStringLiteral("nearest")), QStringLiteral("nearest"));
        QCOMPARE(ShaderPass::normalizeFilterMode(QStringLiteral("mipmap")), QStringLiteral("mipmap"));
        QCOMPARE(ShaderPass::normalizeFilterMode(QStringLiteral("linear")), QStringLiteral("linear"));
        QCOMPARE(ShaderPass::normalizeFilterMode(QStringLiteral("")), QStringLiteral("linear"));

        QCOMPARE(ShaderPass::wrapModeToRhiAddress(QStringLiteral("repeat")), QRhiSampler::Repeat);
        QCOMPARE(ShaderPass::wrapModeToRhiAddress(QStringLiteral("mirror")), QRhiSampler::Mirror);
        QCOMPARE(ShaderPass::wrapModeToRhiAddress(QStringLiteral("clamp")), QRhiSampler::ClampToEdge);
    }

    void extraBindingValidation()
    {
        PhosphorRendering::ShaderPass pass;
        QVERIFY(!pass.setExtraBinding(0, nullptr, nullptr)); // UBO slot
        QVERIFY(!pass.setExtraBinding(2, nullptr, nullptr)); // buffer channel
        QVERIFY(!pass.setExtraBinding(11, nullptr, nullptr)); // user texture 0
        QVERIFY(!pass.setExtraBinding(16, nullptr, nullptr)); // depth
        QVERIFY(!pass.setExtraBinding(32, nullptr, nullptr)); // past max

        QVERIFY(pass.setExtraBinding(1, nullptr, nullptr)); // free-in-gap
        QVERIFY(pass.setExtraBinding(17, nullptr, nullptr)); // first extra above reserved
        QVERIFY(pass.removeExtraBinding(1));
        QVERIFY(!pass.removeExtraBinding(1));
        QVERIFY(pass.removeExtraBinding(17));
    }

    void singlePassNullRhiAndExtension()
    {
        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(160, 90)));

        PhosphorRendering::ShaderPass pass;
        auto ext = std::make_shared<DummyExtension>();
        pass.setUniformExtension(ext);
        pass.setVertexShaderSource(QString::fromLatin1(kSimpleVert));
        pass.setFragmentShaderSource(QString::fromLatin1(kSimpleFrag));
        pass.setTime(1.5);
        pass.setFrame(3);
        pass.setGridSubdivisions(4);

        QRhiCommandBuffer* cb = nullptr;
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        QVERIFY(cb != nullptr);

        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 160, 90), 0.8f);
        QVERIFY2(pass.isShaderReady(), qPrintable(pass.shaderError()));
        QVERIFY(pass.isReadyToRender());
        QVERIFY(ext->writes() >= 1);

        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(0, 0, 160, 90));
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        // Second frame with only extension dirty and offscreen rect (skipped safely)
        ext->setVal(2.5f);
        const int prevWrites = ext->writes();
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 160, 90), 0.8f);
        QCOMPARE(ext->writes(), prevWrites + 1);
        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(500, 500, 50, 50)); // clipped empty
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        pass.releaseResources();
        QVERIFY(!pass.isReadyToRender());
    }

    void externalSourceTextureOverride()
    {
        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(64, 64)));

        std::unique_ptr<QRhiTexture> extTex(fx.rhi->newTexture(QRhiTexture::RGBA8, QSize(32, 32)));
        QVERIFY(extTex->create());

        PhosphorRendering::ShaderPass pass;
        int frameRequests = 0;
        pass.setRequestFrameCallback([&frameRequests]() {
            ++frameRequests;
        });
        pass.setVertexShaderSource(QString::fromLatin1(kSimpleVert));
        pass.setFragmentShaderSource(QString::fromLatin1(kSimpleFrag));

        // False-to-false override call is a no-op and must not request a frame.
        pass.setSourceTextureOverride(false);
        QCOMPARE(frameRequests, 0);

        // Enable override with null texture first (transparent fallback path).
        pass.setSourceTextureOverride(true);
        QVERIFY(pass.hasSourceTextureOverride());
        pass.setExternalSourceTexture(nullptr);

        QRhiCommandBuffer* cb = nullptr;
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QVERIFY(pass.isReadyToRender());
        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(0, 0, 64, 64));
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        // Attach a live external texture. Because source resolution runs before
        // syncBaseUniforms(), iTextureResolution[0] updates in the same frame
        // without needing an extra retry frame request.
        const int beforeSwap = frameRequests;
        pass.setExternalSourceTexture(extTex.get());
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QCOMPARE(frameRequests, beforeSwap);
        QVERIFY(pass.isReadyToRender());
        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(0, 0, 64, 64));
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        // Regression: detach external texture, destroy it immediately, dirty
        // uniforms via setTime(), and verify prepare()/render() do not touch
        // the freed texture pointer.
        pass.setExternalSourceTexture(nullptr);
        QVERIFY(!pass.isReadyToRender());
        extTex.reset();
        pass.setTime(2.0);
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QVERIFY(pass.isReadyToRender());
        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(0, 0, 64, 64));
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        // Clearing override marks dirty and requests another frame.
        const int beforeClear = frameRequests;
        pass.setSourceTextureOverride(false);
        QVERIFY(!pass.hasSourceTextureOverride());
        QVERIFY(frameRequests > beforeClear);

        // Repeated false-to-false clear is a no-op.
        const int afterClear = frameRequests;
        pass.setSourceTextureOverride(false);
        QCOMPARE(frameRequests, afterClear);

        pass.releaseResources();
    }

    void multipassPingPongAndWarmBake()
    {
        QTest::failOnWarning();

        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeFile = [&](const QString& name, const char* content) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                return QString();
            }
            QTextStream(&f) << content;
            return path;
        };

        const QString vertPath = writeFile(QStringLiteral("quad.vert"), kSimpleVert);
        const QString fragPath = writeFile(QStringLiteral("image.frag"), kSimpleFrag);
        const QString bufPath = writeFile(QStringLiteral("buf.frag"), kBufferFrag);
        QVERIFY(!vertPath.isEmpty());
        QVERIFY(!fragPath.isEmpty());
        QVERIFY(!bufPath.isEmpty());

        const auto bufCompile = PhosphorRendering::ShaderCompiler::compileFromFile(bufPath, {});
        QVERIFY2(bufCompile.success, qPrintable(bufCompile.error));

        const auto warm = PhosphorRendering::warmShaderBakeCacheForPaths(vertPath, fragPath);
        QVERIFY2(warm.success, qPrintable(warm.errorMessage));

        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(96, 96)));

        PhosphorRendering::ShaderPass pass;
        int frameRequests = 0;
        pass.setRequestFrameCallback([&frameRequests]() {
            ++frameRequests;
        });
        QVERIFY(pass.loadVertexShader(vertPath));
        QVERIFY(pass.loadFragmentShader(fragPath));
        pass.setBufferShaderPath(bufPath);
        pass.setBufferFeedback(true);
        pass.setBufferScale(0.5);
        QVERIFY(pass.setBufferWrap(QStringLiteral("repeat")));
        QVERIFY(!pass.setBufferWrap(QStringLiteral("repeat")));
        QVERIFY(pass.setBufferFilter(QStringLiteral("nearest")));
        QVERIFY(!pass.setBufferFilter(QStringLiteral("nearest")));

        for (int frame = 0; frame < 3; ++frame) {
            pass.setFrame(frame);
            const int requestsBefore = frameRequests;
            QRhiCommandBuffer* cb = nullptr;
            QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
            pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 96, 96), 1.0f);
            QVERIFY2(pass.isShaderReady(), qPrintable(pass.shaderError()));
            QVERIFY(pass.isReadyToRender());
            // Frame 0 requests frames when creating buffer targets and clearing ping-pong
            // feedback targets. Steady-state frames 1 and 2 must not trigger retries.
            if (frame > 0) {
                QCOMPARE(frameRequests, requestsBefore);
            }
            cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
            pass.render(cb, fx.rt.get(), QRectF(0, 0, 96, 96));
            cb->endPass();
            QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);
        }

        // Verify frame 0 actually created the buffer targets and cleared feedback.
        QVERIFY(frameRequests >= 2);

        pass.releaseResources();
        PhosphorRendering::ShaderCompiler::clearCache();
    }
};

QTEST_MAIN(TestShaderPass)
#include "test_shaderpass.moc"
