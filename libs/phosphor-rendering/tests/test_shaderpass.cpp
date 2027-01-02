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

#include <array>
#include <limits>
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

class SpyProfile final : public PhosphorShaders::BaseUniformProfile
{
public:
    void fill(const PhosphorShaders::UboFrameState& state) override
    {
        lastState = state;
        ++fillCount;
        PhosphorShaders::BaseUniformProfile::fill(state);
    }

    PhosphorShaders::UboFrameState lastState{};
    int fillCount = 0;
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

struct OffscreenFrameGuard
{
    QRhi* rhi = nullptr;
    bool active = false;
    ~OffscreenFrameGuard()
    {
        if (active && rhi) {
            rhi->endOffscreenFrame();
        }
    }
    QRhi::FrameOpResult end()
    {
        if (!active || !rhi) {
            return QRhi::FrameOpError;
        }
        active = false;
        return rhi->endOffscreenFrame();
    }
};

bool runPassFrame(NullRhiFixture& fx, PhosphorRendering::ShaderPass& pass, const QRectF& rect, QString* outError)
{
    QRhiCommandBuffer* cb = nullptr;
    if (fx.rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess || !cb) {
        if (outError) {
            *outError = QStringLiteral("beginOffscreenFrame failed");
        }
        return false;
    }
    OffscreenFrameGuard guard{fx.rhi.get(), true};
    pass.prepare(fx.rhi.get(), cb, fx.rt.get(), rect, 1.0f);
    if (!pass.isReadyToRender()) {
        if (outError) {
            *outError = QStringLiteral("pass not ready: ") + pass.shaderError();
        }
        return false;
    }
    cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
    pass.render(cb, fx.rt.get(), rect);
    cb->endPass();
    if (guard.end() != QRhi::FrameOpSuccess) {
        if (outError) {
            *outError = QStringLiteral("endOffscreenFrame failed");
        }
        return false;
    }
    return true;
}

} // namespace

class TestShaderPass : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void theScissorStaysInsideTheOutputAndTheClip_data()
    {
        QTest::addColumn<QRectF>("rect");
        QTest::addColumn<QRect>("viewport");
        QTest::addColumn<QRect>("scissor");
        QTest::addColumn<QRect>("clipped");

        // The output is 100 x 80, and the clip is its lower half: y 0 to 40, because framebuffer y points up.
        QTest::newRow("across the clip") << QRectF(10, 20, 30, 40) << QRect(10, 20, 30, 40) << QRect(10, 20, 30, 40)
                                         << QRect(10, 20, 30, 20);
        QTest::newRow("inside the clip") << QRectF(10, 50, 30, 20) << QRect(10, 10, 30, 20) << QRect(10, 10, 30, 20)
                                         << QRect(10, 10, 30, 20);
        QTest::newRow("outside the clip")
            << QRectF(10, 0, 30, 20) << QRect(10, 60, 30, 20) << QRect(10, 60, 30, 20) << QRect();
        QTest::newRow("past the top left")
            << QRectF(-10, -10, 30, 60) << QRect(-10, 30, 30, 60) << QRect(0, 30, 20, 50) << QRect(0, 30, 20, 10);
        QTest::newRow("past the bottom right")
            << QRectF(90, 70, 30, 20) << QRect(90, -10, 30, 20) << QRect(90, 0, 10, 10) << QRect(90, 0, 10, 10);
        QTest::newRow("outside the output") << QRectF(200, 0, 30, 20) << QRect(200, 60, 30, 20) << QRect() << QRect();
        // Each edge is rounded, not the size, so two items side by side have no gap.
        QTest::newRow("fractional edges")
            << QRectF(0.4, 0, 30.2, 20) << QRect(0, 60, 31, 20) << QRect(0, 60, 31, 20) << QRect();
        QTest::newRow("no area") << QRectF(10, 10, 0, 20) << QRect() << QRect() << QRect();
        QTest::newRow("negative size") << QRectF(50, 50, -20, -20) << QRect() << QRect() << QRect();
    }

    void theScissorStaysInsideTheOutputAndTheClip()
    {
        QFETCH(QRectF, rect);
        QFETCH(QRect, viewport);
        QFETCH(QRect, scissor);
        QFETCH(QRect, clipped);

        const auto vp = PhosphorRendering::DrawViewport::fromTopLeftRect(rect, QSize(100, 80));
        QCOMPARE(vp.viewport, viewport);
        QCOMPARE(vp.scissor.isEmpty(), scissor.isEmpty());
        if (!scissor.isEmpty()) {
            QCOMPARE(vp.scissor, scissor);
        }
        const QRect both = vp.scissor & QRect(0, 0, 100, 40);
        QCOMPARE(both.isEmpty(), clipped.isEmpty());
        if (!clipped.isEmpty()) {
            QCOMPARE(both, clipped);
        }
    }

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

    void theColorsOfTheOutputReachTheProfile()
    {
        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(64, 64)));
        auto profile = std::make_unique<SpyProfile>();
        SpyProfile* spy = profile.get();
        PhosphorRendering::ShaderPass pass(std::move(profile));
        pass.setVertexShaderSource(QString::fromLatin1(kSimpleVert));
        pass.setFragmentShaderSource(QString::fromLatin1(kSimpleFrag));

        QString err;
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.outputInfo[0], 0.0f);

        std::array<float, 12> fromSrgb{};
        for (std::size_t i = 0; i < fromSrgb.size(); ++i) {
            fromSrgb[i] = static_cast<float>(i);
        }
        pass.setOutputColor(/*isLinear=*/true, 4.0f, fromSrgb);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.outputInfo[0], 1.0f);
        QCOMPARE(spy->lastState.outputInfo[1], 4.0f);
        QCOMPARE(spy->lastState.outputColorMatrix[1][2], 6.0f);
        QCOMPARE(spy->lastState.outputColorMatrix[2][0], 8.0f);

        // No output is darker than the white of SDR content.
        for (const float peak :
             {0.5f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
            pass.setOutputColor(/*isLinear=*/true, peak, fromSrgb);
            QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
            QCOMPARE(spy->lastState.outputInfo[1], 1.0f);
        }

        pass.releaseResources();
    }

    void externalUserAndBackdropTextures()
    {
        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(64, 64)));

        NullRhiFixture foreignFx;
        QVERIFY(foreignFx.init(QSize(32, 32)));

        std::unique_ptr<QRhiTexture> slot0Tex(fx.rhi->newTexture(QRhiTexture::RGBA8, QSize(120, 80)));
        std::unique_ptr<QRhiTexture> slot2Tex(fx.rhi->newTexture(QRhiTexture::RGBA8, QSize(48, 24)));
        std::unique_ptr<QRhiSampler> customSam(fx.rhi->newSampler(
            QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None, QRhiSampler::Repeat, QRhiSampler::Repeat));
        std::unique_ptr<QRhiTexture> backdropTex(fx.rhi->newTexture(QRhiTexture::RGBA8, QSize(64, 64)));
        std::unique_ptr<QRhiTexture> foreignTex(foreignFx.rhi->newTexture(QRhiTexture::RGBA8, QSize(16, 16)));
        QVERIFY(slot0Tex->create());
        QVERIFY(slot2Tex->create());
        QVERIFY(customSam->create());
        QVERIFY(backdropTex->create());
        QVERIFY(foreignTex->create());

        auto profile = std::make_unique<SpyProfile>();
        SpyProfile* spy = profile.get();

        PhosphorRendering::ShaderPass pass(std::move(profile));
        pass.setVertexShaderSource(QString::fromLatin1(kSimpleVert));
        pass.setFragmentShaderSource(QString::fromLatin1(kSimpleFrag));

        QVERIFY(!pass.hasExternalUserTexture(-1));
        QVERIFY(!pass.hasExternalUserTexture(PhosphorRendering::kMaxUserTextures));
        QVERIFY(!pass.hasExternalUserTexture(0));
        QVERIFY(!pass.hasExternalBackdropTexture());

        pass.setExternalUserTexture(0, slot0Tex.get());
        pass.setExternalUserTexture(2, slot2Tex.get(), customSam.get());
        pass.setExternalBackdropTexture(backdropTex.get(), customSam.get());
        QVERIFY(pass.hasExternalUserTexture(0));
        QVERIFY(pass.hasExternalUserTexture(2));
        QVERIFY(pass.hasExternalBackdropTexture());

        QString err;
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.textureResolution[0][0], 120.0f);
        QCOMPARE(spy->lastState.textureResolution[0][1], 80.0f);
        QCOMPARE(spy->lastState.textureResolution[2][0], 48.0f);
        QCOMPARE(spy->lastState.textureResolution[2][1], 24.0f);
        QCOMPARE(spy->lastState.hasBackdrop, 1.0f);

        // Detach live external textures and destroy them immediately before next prepare().
        pass.setExternalUserTexture(0, nullptr);
        pass.setExternalBackdropTexture(nullptr);
        QVERIFY(!pass.isReadyToRender());
        slot0Tex.reset();
        backdropTex.reset();
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.textureResolution[0][0], 1.0f);
        QCOMPARE(spy->lastState.textureResolution[0][1], 1.0f);
        QCOMPARE(spy->lastState.hasBackdrop, 0.0f);

        // Foreign-RHI textures are rejected and fall back to (1, 1) / hasBackdrop == 0.
        pass.setExternalUserTexture(2, foreignTex.get());
        pass.setExternalBackdropTexture(foreignTex.get());
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.textureResolution[2][0], 1.0f);
        QCOMPARE(spy->lastState.textureResolution[2][1], 1.0f);
        QCOMPARE(spy->lastState.hasBackdrop, 0.0f);

        pass.clearExternalUserTexture(0);
        pass.clearExternalUserTexture(2);
        pass.clearExternalBackdropTexture();
        QVERIFY(!pass.hasExternalUserTexture(0));
        QVERIFY(!pass.hasExternalUserTexture(2));
        QVERIFY(!pass.hasExternalBackdropTexture());
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.hasBackdrop, 0.0f);

        pass.releaseResources();
    }

    void prebakedShadersAndBufferPasses()
    {
        auto vertRes = PhosphorRendering::ShaderCompiler::compile(QByteArray(kSimpleVert), QShader::VertexStage);
        auto fragRes = PhosphorRendering::ShaderCompiler::compile(QByteArray(kSimpleFrag), QShader::FragmentStage);
        auto bufRes0 = PhosphorRendering::ShaderCompiler::compile(QByteArray(kBufferFrag), QShader::FragmentStage);
        auto bufRes1 = PhosphorRendering::ShaderCompiler::compile(QByteArray(kBufferFrag), QShader::FragmentStage);
        QVERIFY2(vertRes.shader.isValid(), qPrintable(vertRes.error));
        QVERIFY2(fragRes.shader.isValid(), qPrintable(fragRes.error));
        QVERIFY2(bufRes0.shader.isValid(), qPrintable(bufRes0.error));
        QVERIFY2(bufRes1.shader.isValid(), qPrintable(bufRes1.error));

        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(64, 64)));

        auto profile = std::make_unique<SpyProfile>();
        SpyProfile* spy = profile.get();

        PhosphorRendering::ShaderPass pass(std::move(profile));
        // Invalid and wrong-stage shaders are rejected without mutating shaderError().
        QVERIFY(!pass.setBakedShaders(QShader(), fragRes.shader));
        QVERIFY(!pass.setBakedShaders(fragRes.shader, fragRes.shader));
        QVERIFY(!pass.setBakedShaders(vertRes.shader, vertRes.shader));
        QVERIFY(!pass.isShaderReady());
        QVERIFY(pass.shaderError().isEmpty());

        QVERIFY(pass.setBakedShaders(vertRes.shader, fragRes.shader));
        QVERIFY(pass.isShaderReady());
        QVERIFY(pass.shaderError().isEmpty());

        // Reject invalid / wrong-stage / oversized buffer lists without mutating state.
        QVERIFY(!pass.setBakedBufferShaders({QShader()}));
        QVERIFY(!pass.setBakedBufferShaders({vertRes.shader}));
        QList<QShader> tooMany(PhosphorRendering::kMaxBufferPasses + 1, bufRes0.shader);
        QVERIFY(!pass.setBakedBufferShaders(tooMany));
        QVERIFY(pass.shaderError().isEmpty());

        // Single prebaked buffer pass with feedback.
        QVERIFY(pass.setBakedBufferShaders({bufRes0.shader}));
        QVERIFY(pass.shaderError().isEmpty());
        pass.setBufferFeedback(true);

        QString err;
        pass.setFrame(0);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        pass.setFrame(1);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));

        // Idempotent re-push of identical prebaked shaders must not tear down pipeline/SRB.
        QVERIFY(pass.setBakedShaders(vertRes.shader, fragRes.shader));
        QVERIFY(pass.setBakedBufferShaders({bufRes0.shader}));
        QVERIFY(pass.isReadyToRender());

        // Source-compilation settings (include paths, preamble, entry scaffold)
        // must not arm a source-compile error against prebaked shaders.
        pass.setShaderIncludePaths({QStringLiteral("/nonexistent/include")});
        pass.setParamPreamble(QStringLiteral("#define p_test 1.0\n"));
        pass.setEntryScaffold(QStringLiteral("// prologue\n"), {});
        pass.setFrame(2);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QVERIFY(pass.shaderError().isEmpty());

        // Two-pass prebaked multi-buffer mode.
        pass.setBufferFeedback(false);
        QVERIFY(pass.setBakedBufferShaders({bufRes0.shader, bufRes1.shader}));
        pass.setFrame(3);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        pass.setFrame(4);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.channelResolution[0][0], 64.0f);
        QCOMPARE(spy->lastState.channelResolution[1][0], 64.0f);

        // invalidateBufferShaders() after prebaked buffer passes tears down targets
        // and clears advertised channel resolutions cleanly.
        pass.invalidateBufferShaders();
        QVERIFY(!pass.isReadyToRender());
        pass.setFrame(5);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        QCOMPARE(spy->lastState.channelResolution[0][0], 1.0f);
        QCOMPARE(spy->lastState.channelResolution[1][0], 1.0f);

        // Re-install two-pass prebaked buffers and verify releaseResources() recovery.
        QVERIFY(pass.setBakedBufferShaders({bufRes0.shader, bufRes1.shader}));
        pass.releaseResources();
        QVERIFY(!pass.isReadyToRender());
        pass.setFrame(6);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));

        // Clearing prebaked buffer passes and main shaders works cleanly.
        QVERIFY(pass.setBakedBufferShaders({}));
        QVERIFY(pass.shaderError().isEmpty());
        pass.setFrame(7);
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));
        pass.clearBakedShader();
        QVERIFY(!pass.isShaderReady());
        QVERIFY(!pass.isReadyToRender());
        pass.releaseResources();
        PhosphorRendering::ShaderCompiler::clearCache();
    }

    void blendModeAndBufferFormatOverrides()
    {
        QTest::failOnWarning();

        auto vertRes = PhosphorRendering::ShaderCompiler::compile(QByteArray(kSimpleVert), QShader::VertexStage);
        auto fragRes = PhosphorRendering::ShaderCompiler::compile(QByteArray(kSimpleFrag), QShader::FragmentStage);
        auto bufRes = PhosphorRendering::ShaderCompiler::compile(QByteArray(kBufferFrag), QShader::FragmentStage);
        QVERIFY(vertRes.shader.isValid());
        QVERIFY(fragRes.shader.isValid());
        QVERIFY(bufRes.shader.isValid());

        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(64, 64)));

        PhosphorRendering::ShaderPass pass;
        QCOMPARE(pass.blendMode(), PhosphorRendering::ShaderPass::BlendMode::PremultipliedAlpha);
        QVERIFY(!pass.bufferTextureFormat().has_value());

        QVERIFY(pass.setBakedShaders(vertRes.shader, fragRes.shader));
        QVERIFY(pass.setBakedBufferShaders({bufRes.shader}));
        pass.setBlendMode(PhosphorRendering::ShaderPass::BlendMode::OpaqueReplace);
        QCOMPARE(pass.blendMode(), PhosphorRendering::ShaderPass::BlendMode::OpaqueReplace);
        pass.setBufferTextureFormat(QRhiTexture::RGBA8);
        QCOMPARE(pass.bufferTextureFormat(), std::optional<QRhiTexture::Format>(QRhiTexture::RGBA8));

        QString err;
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));

        // Changing blend mode invalidates pipeline and rebuilds cleanly.
        pass.setBlendMode(PhosphorRendering::ShaderPass::BlendMode::PremultipliedAlpha);
        QVERIFY(!pass.isReadyToRender());
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));

        // Changing or clearing buffer format resets targets and rebuilds cleanly.
        pass.setBufferTextureFormat(QRhiTexture::RGBA16F);
        QVERIFY(!pass.isReadyToRender());
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));

        pass.clearBufferTextureFormat();
        QVERIFY(!pass.bufferTextureFormat().has_value());
        QVERIFY(!pass.isReadyToRender());
        QVERIFY2(runPassFrame(fx, pass, QRectF(0, 0, 64, 64), &err), qPrintable(err));

        pass.releaseResources();
        PhosphorRendering::ShaderCompiler::clearCache();
    }
};

QTEST_MAIN(TestShaderPass)
#include "test_shaderpass.moc"
