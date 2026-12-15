// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRendering/ShaderEffect.h>
#include <PhosphorRendering/ShaderPass.h>
#include <PhosphorRendering/ZoneShaderCommon.h>
#include <PhosphorRendering/ZoneUniformExtension.h>
#include <PhosphorShaders/CustomParamsKey.h>

#include <QColor>
#include <QFile>
#include <QImage>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <rhi/qrhi.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>

#ifndef Q_MOC_RUN
#if defined(__SANITIZE_ADDRESS__)
#define PR_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PR_HAS_ASAN 1
#else
#define PR_HAS_ASAN 0
#endif
#else
#define PR_HAS_ASAN 0
#endif

#if !PR_HAS_ASAN
#include <dlfcn.h>

namespace {
using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);

std::atomic<MallocFn> g_realMalloc{nullptr};
std::atomic<CallocFn> g_realCalloc{nullptr};
std::atomic<ReallocFn> g_realRealloc{nullptr};
std::atomic<FreeFn> g_realFree{nullptr};
std::atomic<bool> g_resolving{false};

alignas(std::max_align_t) unsigned char g_bootstrapPool[16384];
std::atomic<std::size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto addr = reinterpret_cast<std::uintptr_t>(ptr);
    const auto begin = reinterpret_cast<std::uintptr_t>(g_bootstrapPool);
    return addr >= begin && addr < begin + sizeof(g_bootstrapPool);
}

void* bootstrapAlloc(std::size_t bytes) noexcept
{
    constexpr std::size_t kAlign = alignof(std::max_align_t);
    if (bytes > sizeof(g_bootstrapPool)) {
        return nullptr;
    }
    const std::size_t aligned = (bytes + kAlign - 1U) & ~(kAlign - 1U);
    const std::size_t step = aligned == 0U ? kAlign : aligned;
    const std::size_t offset = g_bootstrapOffset.fetch_add(step, std::memory_order_relaxed);
    if (offset > sizeof(g_bootstrapPool) || step > sizeof(g_bootstrapPool) - offset) {
        return nullptr;
    }
    std::memset(g_bootstrapPool + offset, 0, step);
    return g_bootstrapPool + offset;
}

void* bootstrapCalloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (nmemb != 0U && size > sizeof(g_bootstrapPool) / nmemb) {
        return nullptr;
    }
    return bootstrapAlloc(nmemb * size);
}

void resolveAllocators() noexcept
{
    if (g_realMalloc.load(std::memory_order_acquire) != nullptr) {
        return;
    }
    bool expected = false;
    if (!g_resolving.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    g_realFree.store(reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free")), std::memory_order_release);
    g_realCalloc.store(reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc")), std::memory_order_release);
    g_realRealloc.store(reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc")), std::memory_order_release);
    g_realMalloc.store(reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc")), std::memory_order_release);
    g_resolving.store(false, std::memory_order_release);
}

thread_local bool t_countAllocs = false;
thread_local std::size_t t_newCount = 0;
thread_local std::size_t t_mallocCount = 0;
thread_local bool t_inHook = false;

struct AllocCounts
{
    std::size_t newCalls = 0;
    std::size_t mallocCalls = 0;
};

struct ScopedAllocCounter
{
    ScopedAllocCounter()
    {
        resolveAllocators();
        t_newCount = 0;
        t_mallocCount = 0;
        t_countAllocs = true;
    }
    ~ScopedAllocCounter()
    {
        stop();
    }
    AllocCounts stop()
    {
        t_countAllocs = false;
        return AllocCounts{t_newCount, t_mallocCount};
    }
};
} // namespace

extern "C" {

__attribute__((visibility("default"), noinline)) void* malloc(std::size_t size)
{
    MallocFn realFn = g_realMalloc.load(std::memory_order_acquire);
    if (!realFn) {
        resolveAllocators();
        realFn = g_realMalloc.load(std::memory_order_acquire);
        if (!realFn) {
            return bootstrapAlloc(size);
        }
    }
    if (!t_inHook && t_countAllocs) {
        t_inHook = true;
        ++t_mallocCount;
        void* ptr = realFn(size);
        t_inHook = false;
        return ptr;
    }
    return realFn(size);
}

__attribute__((visibility("default"), noinline)) void* calloc(std::size_t nmemb, std::size_t size)
{
    CallocFn realFn = g_realCalloc.load(std::memory_order_acquire);
    if (!realFn) {
        if (g_resolving.load(std::memory_order_acquire)) {
            return bootstrapCalloc(nmemb, size);
        }
        resolveAllocators();
        realFn = g_realCalloc.load(std::memory_order_acquire);
        if (!realFn) {
            return bootstrapCalloc(nmemb, size);
        }
    }
    if (!t_inHook && t_countAllocs) {
        t_inHook = true;
        ++t_mallocCount;
        void* ptr = realFn(nmemb, size);
        t_inHook = false;
        return ptr;
    }
    return realFn(nmemb, size);
}

__attribute__((visibility("default"), noinline)) void* realloc(void* ptr, std::size_t size)
{
    ReallocFn realFn = g_realRealloc.load(std::memory_order_acquire);
    if (!realFn) {
        resolveAllocators();
        realFn = g_realRealloc.load(std::memory_order_acquire);
        if (!realFn) {
            return bootstrapAlloc(size);
        }
    }
    if (isBootstrapPtr(ptr)) {
        void* fresh = realFn(nullptr, size);
        if (fresh && ptr) {
            const auto offset = static_cast<std::size_t>(static_cast<unsigned char*>(ptr) - g_bootstrapPool);
            const std::size_t avail = sizeof(g_bootstrapPool) - offset;
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (!t_inHook && t_countAllocs) {
        t_inHook = true;
        ++t_mallocCount;
        void* res = realFn(ptr, size);
        t_inHook = false;
        return res;
    }
    return realFn(ptr, size);
}

__attribute__((visibility("default"), noinline)) void free(void* ptr)
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    FreeFn realFn = g_realFree.load(std::memory_order_acquire);
    if (!realFn) {
        resolveAllocators();
        realFn = g_realFree.load(std::memory_order_acquire);
        if (!realFn) {
            return;
        }
    }
    realFn(ptr);
}

} // extern "C"

__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size)
{
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* ptr = std::malloc(size == 0 ? 1 : size);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}
#endif
#endif // Q_MOC_RUN

namespace {

const char* kVertSrc = R"(#version 450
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

const char* kFragSrc = R"(#version 450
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

    bool init(const QSize& size = QSize(64, 64))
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

class TestRenderingDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void setShaderParamsDecodesAllSlotsAndIgnoresMalformedKeys()
    {
        PhosphorRendering::ShaderEffect effect;
        QSignalSpy paramsChangedSpy(&effect, &PhosphorRendering::ShaderEffect::shaderParamsChanged);
        QSignalSpy customParamsSpy(&effect, &PhosphorRendering::ShaderEffect::customParamsChanged);
        QSignalSpy customColorsSpy(&effect, &PhosphorRendering::ShaderEffect::customColorsChanged);

        QVariantMap map;
        for (int slot = 0; slot < PhosphorShaders::CustomParams::kFlatSlotCount; ++slot) {
            map.insert(PhosphorShaders::CustomParams::slotKey(slot), 0.125f * static_cast<float>(slot + 1));
        }
        for (int c = 0; c < PhosphorShaders::CustomColors::kColorCount; ++c) {
            if (c % 2 == 0) {
                map.insert(PhosphorShaders::CustomColors::colorKey(c),
                           QColor::fromRgb(10 + c * 10, 20 + c * 5, 30 + c * 4).name(QColor::HexArgb));
            } else {
                map.insert(PhosphorShaders::CustomColors::colorKey(c),
                           QColor::fromRgb(10 + c * 10, 20 + c * 5, 30 + c * 4));
            }
        }
        // Out-of-range and malformed keys must be silently ignored.
        map.insert(QStringLiteral("customParams0_x"), 99.0f);
        map.insert(QStringLiteral("customParams9_x"), 99.0f);
        map.insert(QStringLiteral("customParams1_q"), 99.0f);
        map.insert(QStringLiteral("customParams1_xy"), 99.0f);
        map.insert(QStringLiteral("customColor0"), QStringLiteral("#FF0000"));
        map.insert(QStringLiteral("customColor01"), QStringLiteral("#FF0000"));
        map.insert(QStringLiteral("customColor17"), QStringLiteral("#FF0000"));
        map.insert(QStringLiteral("uTexture4"), QStringLiteral("/nonexistent.png"));
        map.insert(QStringLiteral("uTexture0_extra"), QStringLiteral("repeat"));

        effect.setShaderParams(map);

        QCOMPARE(paramsChangedSpy.count(), 1);
        QCOMPARE(customParamsSpy.count(), PhosphorRendering::kMaxCustomParams);
        QCOMPARE(customColorsSpy.count(), PhosphorRendering::kMaxCustomColors);

        for (int vec = 0; vec < PhosphorRendering::kMaxCustomParams; ++vec) {
            const QVector4D got = effect.customParamAt(vec);
            const int base = vec * 4;
            QCOMPARE(got.x(), 0.125f * static_cast<float>(base + 1));
            QCOMPARE(got.y(), 0.125f * static_cast<float>(base + 2));
            QCOMPARE(got.z(), 0.125f * static_cast<float>(base + 3));
            QCOMPARE(got.w(), 0.125f * static_cast<float>(base + 4));
        }
        for (int c = 0; c < PhosphorRendering::kMaxCustomColors; ++c) {
            const QColor expected = QColor::fromRgb(10 + c * 10, 20 + c * 5, 30 + c * 4);
            QCOMPARE(effect.customColorAt(c), expected);
        }

        // Invalid value types retain the previous slot values.
        QVariantMap badValues = map;
        badValues.insert(QStringLiteral("customParams1_x"), QStringLiteral("not-a-float"));
        badValues.insert(QStringLiteral("customColor1"), QStringLiteral("not-a-color"));
        badValues.insert(QStringLiteral("customColor2"), QString());
        effect.setShaderParams(badValues);

        QCOMPARE(effect.customParamAt(0).x(), 0.125f);
        QCOMPARE(effect.customColorAt(0), QColor::fromRgb(10, 20, 30));
        QCOMPARE(effect.customColorAt(1), QColor::fromRgb(20, 25, 34));

        // Identical map hits equality short-circuit without emitting signals.
        const int beforeParamsCount = paramsChangedSpy.count();
        effect.setShaderParams(badValues);
        QCOMPARE(paramsChangedSpy.count(), beforeParamsCount);
    }

    void setShaderParamsReentrantSignalMutationIsSafe()
    {
        PhosphorRendering::ShaderEffect effect;
        QVariantMap callerMap;
        callerMap.insert(QStringLiteral("customParams1_x"), 0.5f);
        callerMap.insert(QStringLiteral("customParams2_x"), 0.75f);
        callerMap.insert(QStringLiteral("customColor1"), QStringLiteral("#112233"));
        callerMap.insert(QStringLiteral("uTexture0_wrap"), QStringLiteral("repeat"));

        bool firedOnce = false;
        QObject::connect(&effect, &PhosphorRendering::ShaderEffect::customParamsChanged, &effect, [&]() {
            if (firedOnce) {
                return;
            }
            firedOnce = true;
            // Mutate callerMap (forcing CoW detach) and re-enter setShaderParams
            // (replacing m_shaderParams so only the outer pinned copy keeps the
            // original QMapData alive). Also edit an untouched lane of slot 1.
            effect.setCustomParamAt(1, QVector4D(0.0f, 42.0f, 0.0f, 0.0f));
            callerMap.insert(QStringLiteral("customParams1_x"), 0.9f);
            callerMap.remove(QStringLiteral("customColor1"));
            effect.setShaderParams(callerMap);
        });

        effect.setShaderParams(callerMap);
        QVERIFY(firedOnce);
        // Untouched lane y of customParams2 set by the slot must survive the
        // outer commit of customParams2_x.
        QCOMPARE(effect.customParamAt(1).x(), 0.75f);
        QCOMPARE(effect.customParamAt(1).y(), 42.0f);
        // Outer loop decoded customColor1 from pinnedParams safely without UAF.
        QCOMPARE(effect.customColorAt(0), QColor(QStringLiteral("#112233")));
    }

    void setShaderParamsUserTextureSvgAndOverrideRecovery()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString pngPath = dir.filePath(QStringLiteral("tile.png"));
        QImage src(16, 16, QImage::Format_RGBA8888);
        src.fill(QColor(255, 0, 128, 255));
        QVERIFY(src.save(pngPath));

        const QString svgPath = dir.filePath(QStringLiteral("mark.svg"));
        {
            QFile f(svgPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write(
                "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"32\">"
                "<rect width=\"32\" height=\"32\" fill=\"#00ff00\"/></svg>");
        }

        // Valid loads must emit no warnings.
        QTest::failOnWarning();

        PhosphorRendering::ShaderEffect effect;
        QVariantMap map;
        map.insert(QStringLiteral("uTexture0"), pngPath);
        map.insert(QStringLiteral("uTexture0_wrap"), QStringLiteral("repeat"));
        map.insert(QStringLiteral("uTexture1"), svgPath);
        map.insert(QStringLiteral("uTexture1_svgSize"), 128);
        map.insert(QStringLiteral("uTexture1_wrap"), QStringLiteral("mirror"));
        effect.setShaderParams(map);

        // SVG size-only update re-rasterizes without re-specifying path.
        // Delete the SVG file first so a working reload emits the load-failure
        // warning (proving the uTexture1_svgSize key decoded and triggered reload).
        QVERIFY(QFile::remove(svgPath));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("Cannot open file.*mark\\.svg")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("failed to load user texture slot 1")));
        QVariantMap resizeOnly;
        resizeOnly.insert(QStringLiteral("uTexture1_svgSize"), 256);
        effect.setShaderParams(resizeOnly);

        // Restore SVG and re-push `map` so m_shaderParams == map before testing
        // identical-map override recovery.
        {
            QFile f(svgPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write(
                "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"32\">"
                "<rect width=\"32\" height=\"32\" fill=\"#00ff00\"/></svg>");
        }
        effect.setShaderParams(map);
        QCOMPARE(effect.shaderParams(), map);

        // Direct setUserTexture override followed by an IDENTICAL params map
        // must bypass the equality short-circuit and attempt reload of slot 0.
        // Removing pngPath proves the reload actually runs.
        QImage direct(8, 8, QImage::Format_RGBA8888);
        direct.fill(Qt::blue);
        effect.setUserTexture(0, direct);
        QVERIFY(QFile::remove(pngPath));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("failed to load user texture slot 0")));
        effect.setShaderParams(map);

        // Clearing path resets slot cleanly without warnings.
        QVariantMap clearMap = map;
        clearMap.insert(QStringLiteral("uTexture0"), QString());
        effect.setShaderParams(clearMap);
        QCOMPARE(effect.shaderParams().value(QStringLiteral("uTexture0")).toString(), QString());
    }

    void audioSpectrumClampingAndNoOpGuards()
    {
        PhosphorRendering::ShaderEffect effect;
        QSignalSpy spy(&effect, &PhosphorRendering::ShaderEffect::audioSpectrumChanged);

        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float posInf = std::numeric_limits<float>::infinity();
        const float negInf = -std::numeric_limits<float>::infinity();
        const QVector<float> raw = {-0.5f, 0.0f, 0.4f, 1.5f, nan, posInf, negInf};
        effect.setAudioSpectrum(raw);
        QCOMPARE(spy.count(), 1);

        const QVector<float> stored = effect.audioSpectrumVariant().value<QVector<float>>();
        QCOMPARE(stored.size(), 7);
        QCOMPARE(stored[0], 0.0f);
        QCOMPARE(stored[1], 0.0f);
        QCOMPARE(stored[2], 0.4f);
        QCOMPARE(stored[3], 1.0f);
        QCOMPARE(stored[4], 0.0f);
        QCOMPARE(stored[5], 1.0f);
        QCOMPARE(stored[6], 0.0f);

        // Identical post-clamp inputs must not emit.
        effect.setAudioSpectrum({-2.0f, 0.0f, 0.4f, 3.0f, nan, 2.0f, -1.0f});
        QCOMPARE(spy.count(), 1);

        // QVariantList path with invalid element maps to 0.0f and respects no-op guard.
        QVariantList list = {QStringLiteral("bad"), 0.0, 0.4, 2.5, 0.0, 1.0, -3.0};
        effect.setAudioSpectrumVariant(QVariant::fromValue(list));
        QCOMPARE(spy.count(), 1);

        list[2] = 0.75;
        effect.setAudioSpectrumVariant(QVariant::fromValue(list));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(effect.audioSpectrumVariant().value<QVector<float>>()[2], 0.75f);

        // Span setter updates cleanly.
        const std::array<float, 3> spanData = {0.2f, 0.8f, 1.2f};
        effect.setAudioSpectrumSpan(spanData);
        QCOMPARE(spy.count(), 3);
        const QVector<float> afterSpan = effect.audioSpectrumVariant().value<QVector<float>>();
        QCOMPARE(afterSpan.size(), 3);
        QCOMPARE(afterSpan[0], 0.2f);
        QCOMPARE(afterSpan[1], 0.8f);
        QCOMPARE(afterSpan[2], 1.0f);
    }

    void shaderPassExtraBindingsAndAudioUploadLifecycle()
    {
        NullRhiFixture fx;
        QVERIFY(fx.init(QSize(64, 64)));

        std::unique_ptr<QRhiTexture> texA(fx.rhi->newTexture(QRhiTexture::RGBA8, QSize(16, 16)));
        std::unique_ptr<QRhiTexture> texB(fx.rhi->newTexture(QRhiTexture::RGBA8, QSize(16, 16)));
        std::unique_ptr<QRhiSampler> sam(fx.rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                                            QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        QVERIFY(texA->create());
        QVERIFY(texB->create());
        QVERIFY(sam->create());

        PhosphorRendering::ShaderPass pass;
        pass.setVertexShaderSource(QString::fromLatin1(kVertSrc));
        pass.setFragmentShaderSource(QString::fromLatin1(kFragSrc));

        QVERIFY(!pass.setExtraBinding(-1, texA.get(), sam.get()));
        QVERIFY(!pass.setExtraBinding(0, texA.get(), sam.get()));
        QVERIFY(!pass.setExtraBinding(16, texA.get(), sam.get()));
        QVERIFY(!pass.setExtraBinding(32, texA.get(), sam.get()));
        QVERIFY(!pass.removeExtraBinding(-1));
        QVERIFY(!pass.removeExtraBinding(32));
        QVERIFY(!pass.removeExtraBinding(1));

        QVERIFY(pass.setExtraBinding(31, texB.get(), sam.get()));
        QVERIFY(pass.setExtraBinding(1, texA.get(), sam.get()));
        QVERIFY(pass.setExtraBinding(17, texA.get(), sam.get()));

        const std::array<float, 8> bars8 = {-1.0f, 0.0f, 0.25f, 0.5f,
                                            0.75f, 1.0f, 2.0f,  std::numeric_limits<float>::quiet_NaN()};
        pass.setAudioSpectrumSpan(bars8);

        QRhiCommandBuffer* cb = nullptr;
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QVERIFY(pass.isReadyToRender());
        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(0, 0, 64, 64));
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        // Idempotent re-push of the same extra binding must keep the pipeline ready.
        QVERIFY(pass.setExtraBinding(1, texA.get(), sam.get()));
        QVERIFY(pass.isReadyToRender());

        // Audio shrink to 4 bars, then empty, then releaseResources + post-release recovery.
        const std::array<float, 4> bars4 = {0.1f, 0.2f, 0.3f, 0.4f};
        pass.setAudioSpectrumSpan(bars4);
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        pass.setAudioSpectrumSpan({});
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        QVERIFY(pass.removeExtraBinding(1));
        QVERIFY(pass.removeExtraBinding(17));
        QVERIFY(pass.removeExtraBinding(31));
        QVERIFY(!pass.removeExtraBinding(1));

        pass.releaseResources();
        QVERIFY(!pass.isReadyToRender());

        // Post-release recovery must recreate audio texture and staging image cleanly.
        pass.setAudioSpectrumSpan(bars4);
        QCOMPARE(fx.rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
        pass.prepare(fx.rhi.get(), cb, fx.rt.get(), QRectF(0, 0, 64, 64), 1.0f);
        QVERIFY(pass.isReadyToRender());
        cb->beginPass(fx.rt.get(), Qt::black, {1.0f, 0});
        pass.render(cb, fx.rt.get(), QRectF(0, 0, 64, 64));
        cb->endPass();
        QCOMPARE(fx.rhi->endOffscreenFrame(), QRhi::FrameOpSuccess);

        pass.releaseResources();
        QVERIFY(!pass.isReadyToRender());
    }

    void zoneUniformExtensionDirtyTrackingAndTailZeroing()
    {
        PhosphorRendering::ZoneUniformExtension ext;
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        QVERIFY(!ext.isDirty());

        QVector<PhosphorRendering::ZoneData> zones(3);
        for (int i = 0; i < 3; ++i) {
            zones[i].rect = QRectF(i * 100.0, 10.0, 80.0, 200.0);
            zones[i].fillColor = QColor::fromRgbF(0.25f, 0.5f, 0.75f, 1.0f);
            zones[i].borderColor = QColor::fromRgbF(1.0f, 0.5f, 0.25f, 0.5f);
            zones[i].borderRadius = 8.0f;
            zones[i].borderWidth = 2.0f;
            zones[i].isHighlighted = (i == 1);
            zones[i].zoneNumber = i + 1;
        }

        ext.updateFromZones(zones);
        QVERIFY(ext.isDirty());
        ext.clearDirty();

        // Identical payload must not re-dirty the UBO.
        ext.updateFromZones(zones);
        QVERIFY(!ext.isDirty());

        // Verify serialized layout matches ZoneShaderUniforms.
        PhosphorRendering::ZoneShaderUniforms ubo = {};
        ext.write(reinterpret_cast<char*>(&ubo),
                  static_cast<int>(offsetof(PhosphorRendering::ZoneShaderUniforms, zoneRects)));
        QCOMPARE(ubo.zoneRects[1][0], 100.0f);
        QCOMPARE(ubo.zoneRects[1][2], 80.0f);
        QCOMPARE(ubo.zoneParams[1][2], 1.0f);
        QCOMPARE(ubo.zoneParams[2][3], 3.0f);

        // Shrinking from 3 zones to 1 zeroes slots 1 and 2 and marks dirty.
        ext.updateFromZonesSpan(std::span<const PhosphorRendering::ZoneData>(zones.constData(), 1));
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.write(reinterpret_cast<char*>(&ubo),
                  static_cast<int>(offsetof(PhosphorRendering::ZoneShaderUniforms, zoneRects)));
        QCOMPARE(ubo.zoneRects[0][2], 80.0f);
        QCOMPARE(ubo.zoneRects[1][0], 0.0f);
        QCOMPARE(ubo.zoneRects[1][2], 0.0f);
        QCOMPARE(ubo.zoneParams[2][3], 0.0f);

        // Overflow past MaxZones clamps cleanly at MaxZones.
        QVector<PhosphorRendering::ZoneData> oversized(PhosphorRendering::MaxZones + 10);
        oversized[PhosphorRendering::MaxZones - 1].zoneNumber = 64;
        oversized[PhosphorRendering::MaxZones].zoneNumber = 65;
        ext.updateFromZones(oversized);
        QVERIFY(ext.isDirty());
        ext.write(reinterpret_cast<char*>(&ubo),
                  static_cast<int>(offsetof(PhosphorRendering::ZoneShaderUniforms, zoneRects)));
        QCOMPARE(ubo.zoneParams[PhosphorRendering::MaxZones - 1][3], 64.0f);
    }

    void zeroSteadyStateHeapAllocationsOnHotPaths()
    {
#if PR_HAS_ASAN
        QSKIP("Global allocator interposition is disabled under AddressSanitizer");
#else
        std::array<float, 64> specA{};
        std::array<float, 64> specB{};
        for (std::size_t i = 0; i < 64; ++i) {
            specA[i] = static_cast<float>(i) / 64.0f;
            specB[i] = static_cast<float>(63 - i) / 64.0f;
        }

        // Positive cross-DSO controls:
        // 1) Default ShaderPass construction allocates BaseUniformProfile via
        //    operator new inside libPhosphorRenderingCore.so.
        // 2) First setAudioSpectrumSpan allocates QVector<float> via QArrayData
        //    -> malloc inside libPhosphorRenderingCore.so.
        AllocCounts probeNewCounts{};
        AllocCounts probeMallocCounts{};
        {
            ScopedAllocCounter newCounter;
            PhosphorRendering::ShaderPass probePass;
            probeNewCounts = newCounter.stop();

            ScopedAllocCounter mallocCounter;
            probePass.setAudioSpectrumSpan(specA);
            probeMallocCounts = mallocCounter.stop();
        }
        QVERIFY2(probeNewCounts.newCalls > 0U, "operator new interposition did not observe cross-DSO allocation");
        QVERIFY2(probeMallocCounts.mallocCalls > 0U, "malloc interposition did not observe cross-DSO Qt allocation");

        // 1. ShaderEffect::setAudioSpectrumSpan steady state (changed + unchanged).
        PhosphorRendering::ShaderEffect effect;
        effect.setAudioSpectrumSpan(specA); // warm buffer capacity

        AllocCounts effectAudioAllocs{};
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 16; ++i) {
                effect.setAudioSpectrumSpan((i & 1) ? std::span<const float>(specA) : std::span<const float>(specB));
            }
            effect.setAudioSpectrumSpan(specB); // unchanged no-op
            effectAudioAllocs = counter.stop();
        }
        QCOMPARE(effectAudioAllocs.newCalls, static_cast<std::size_t>(0));
        QCOMPARE(effectAudioAllocs.mallocCalls, static_cast<std::size_t>(0));

        // 2. ShaderEffect::setShaderParams steady state (params + QColor keys).
        QVariantMap paramsA;
        QVariantMap paramsB;
        for (int i = 0; i < 8; ++i) {
            paramsA.insert(PhosphorShaders::CustomParams::slotKey(i), 0.1f + 0.05f * static_cast<float>(i));
            paramsB.insert(PhosphorShaders::CustomParams::slotKey(i), 0.2f + 0.05f * static_cast<float>(i));
        }
        paramsA.insert(PhosphorShaders::CustomColors::colorKey(0), QColor(20, 40, 60));
        paramsB.insert(PhosphorShaders::CustomColors::colorKey(0), QColor(30, 50, 70));
        effect.setShaderParams(paramsA); // warm

        AllocCounts setParamsAllocs{};
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 16; ++i) {
                effect.setShaderParams((i & 1) ? paramsA : paramsB);
            }
            setParamsAllocs = counter.stop();
        }
        QCOMPARE(setParamsAllocs.newCalls, static_cast<std::size_t>(0));
        QCOMPARE(setParamsAllocs.mallocCalls, static_cast<std::size_t>(0));

        // 3. ShaderPass steady-state audio, buffer paths, and extra bindings.
        PhosphorRendering::ShaderPass pass;
        pass.setAudioSpectrumSpan(specA); // warm capacity
        const QStringList paths = {
            QStringLiteral("/shaders/p0.frag"),
            QStringLiteral("/shaders/p1.frag"),
            QStringLiteral("/shaders/p2.frag"),
        };
        pass.setBufferShaderPaths(paths);
        const QString singlePath = QStringLiteral("/shaders/p0.frag");

        AllocCounts passHotAllocs{};
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 16; ++i) {
                pass.setAudioSpectrumSpan((i & 1) ? std::span<const float>(specA) : std::span<const float>(specB));
                pass.setBufferShaderPaths(paths);
                pass.setExtraBinding(1, nullptr, nullptr);
                pass.removeExtraBinding(1);
            }
            passHotAllocs = counter.stop();
        }
        QCOMPARE(passHotAllocs.newCalls, static_cast<std::size_t>(0));
        QCOMPARE(passHotAllocs.mallocCalls, static_cast<std::size_t>(0));

        pass.setBufferShaderPath(singlePath);
        AllocCounts singlePathAllocs{};
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 16; ++i) {
                pass.setBufferShaderPath(singlePath);
            }
            singlePathAllocs = counter.stop();
        }
        QCOMPARE(singlePathAllocs.newCalls, static_cast<std::size_t>(0));
        QCOMPARE(singlePathAllocs.mallocCalls, static_cast<std::size_t>(0));
#endif
    }
};

QTEST_MAIN(TestRenderingDod)
#include "test_rendering_dod.moc"
