// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurface/DecorationProfile.h>
#include <PhosphorSurface/DecorationProfileTree.h>
#include <PhosphorSurface/DecorationSurfaceRegistry.h>
#include <PhosphorSurface/SurfaceChainCompose.h>
#include <PhosphorSurface/SurfaceShaderContract.h>
#include <PhosphorSurface/SurfaceShaderEffect.h>
#include <PhosphorSurface/SurfaceShaderRegistry.h>
#include <PhosphorSurface/SurfaceThemeResolve.h>
#include <PhosphorSurface/SurfaceUniformProfile.h>
#include <PhosphorSurface/SurfaceWindowStateResolve.h>

#include <QColor>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <new>

using namespace PhosphorSurfaceShaders;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_SURFACE_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_SURFACE_HAS_SANITIZER 1
#else
#define PHOSPHOR_SURFACE_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_SURFACE_HAS_SANITIZER 0
#endif

#ifndef Q_MOC_RUN
#if !PHOSPHOR_SURFACE_HAS_SANITIZER

namespace {

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);

std::atomic<MallocFn> g_realMalloc{nullptr};
std::atomic<CallocFn> g_realCalloc{nullptr};
std::atomic<ReallocFn> g_realRealloc{nullptr};
std::atomic<FreeFn> g_realFree{nullptr};
// 0 = uninitialized, 1 = resolving, 2 = ready.
std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

alignas(16) unsigned char g_bootstrapBuf[16384];
std::atomic<std::size_t> g_bootstrapOff{0};

bool isBootstrapPtr(const void* p) noexcept
{
    const auto addr = reinterpret_cast<std::uintptr_t>(p);
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    return addr >= base && addr < base + sizeof(g_bootstrapBuf);
}

void* bootstrapAllocAligned(std::size_t size, std::size_t alignment) noexcept
{
    const std::size_t effAlign = alignment < 16U ? 16U : alignment;
    const std::size_t bytes = size == 0 ? 1U : size;
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    std::size_t cur = g_bootstrapOff.load(std::memory_order_relaxed);
    for (;;) {
        const std::uintptr_t addr = (base + cur + effAlign - 1U) & ~(effAlign - 1U);
        const std::size_t next = static_cast<std::size_t>(addr - base) + bytes;
        if (next > sizeof(g_bootstrapBuf)) {
            return nullptr;
        }
        if (g_bootstrapOff.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return reinterpret_cast<void*>(addr);
        }
    }
}

void* bootstrapAlloc(std::size_t size) noexcept
{
    return bootstrapAllocAligned(size, 16U);
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2 || t_resolving) {
        return;
    }
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        t_resolving = true;
        g_realMalloc.store(reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc")), std::memory_order_relaxed);
        g_realCalloc.store(reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc")), std::memory_order_relaxed);
        g_realRealloc.store(reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc")), std::memory_order_relaxed);
        g_realFree.store(reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free")), std::memory_order_relaxed);
        t_resolving = false;
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
}

__attribute__((constructor(101))) void preResolveAllocators() noexcept
{
    resolveAllocators();
}

thread_local bool t_countAllocs = false;
thread_local std::uint64_t t_newCount = 0;
thread_local std::uint64_t t_mallocCount = 0;

struct ScopedAllocCounter
{
    ScopedAllocCounter() noexcept
    {
        resolveAllocators();
        t_newCount = 0;
        t_mallocCount = 0;
        t_countAllocs = true;
    }
    ~ScopedAllocCounter() noexcept
    {
        t_countAllocs = false;
    }
    void stop() noexcept
    {
        t_countAllocs = false;
    }
    std::uint64_t newAllocs() const noexcept
    {
        return t_newCount;
    }
    std::uint64_t mallocAllocs() const noexcept
    {
        return t_mallocCount;
    }
    std::uint64_t totalAllocs() const noexcept
    {
        return t_newCount + t_mallocCount;
    }
};

} // namespace

extern "C" __attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realMalloc.load(std::memory_order_relaxed)(size);
}

extern "C" __attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > SIZE_MAX / nmemb) {
                return nullptr;
            }
            const std::size_t total = nmemb * size;
            void* p = bootstrapAlloc(total);
            if (p) {
                std::memset(p, 0, total);
            }
            return p;
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realCalloc.load(std::memory_order_relaxed)(nmemb, size);
}

extern "C" __attribute__((visibility("default"))) void* realloc(void* ptr, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (size == 0) {
                return nullptr;
            }
            void* fresh = bootstrapAlloc(size);
            if (fresh && ptr && isBootstrapPtr(ptr)) {
                const std::size_t avail = static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf))
                                                                   - static_cast<unsigned char*>(ptr));
                std::memcpy(fresh, ptr, size < avail ? size : avail);
            }
            return fresh;
        }
        resolveAllocators();
    }
    if (isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (t_countAllocs) {
            ++t_mallocCount;
        }
        void* fresh = g_realMalloc.load(std::memory_order_relaxed)(size);
        if (fresh) {
            const std::size_t avail =
                static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf)) - static_cast<unsigned char*>(ptr));
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realRealloc.load(std::memory_order_relaxed)(ptr, size);
}

extern "C" __attribute__((visibility("default"))) void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        resolveAllocators();
    }
    g_realFree.load(std::memory_order_relaxed)(ptr);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAlloc(size);
            if (!p) {
                std::abort();
            }
            return p;
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = g_realMalloc.load(std::memory_order_relaxed)(size == 0 ? 1 : size);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    return g_realMalloc.load(std::memory_order_relaxed)(size == 0 ? 1 : size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    const std::size_t a = static_cast<std::size_t>(align);
    const std::size_t effectiveAlign = a < sizeof(void*) ? sizeof(void*) : a;
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, effectiveAlign);
            if (!p) {
                std::abort();
            }
            return p;
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    if (posix_memalign(&p, effectiveAlign, size == 0 ? 1 : size) != 0) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    const std::size_t a = static_cast<std::size_t>(align);
    const std::size_t effectiveAlign = a < sizeof(void*) ? sizeof(void*) : a;
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, effectiveAlign);
        }
        resolveAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    if (posix_memalign(&p, effectiveAlign, size == 0 ? 1 : size) != 0) {
        return nullptr;
    }
    return p;
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        resolveAllocators();
    }
    g_realFree.load(std::memory_order_relaxed)(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

#endif // !PHOSPHOR_SURFACE_HAS_SANITIZER
#endif // Q_MOC_RUN

namespace {

SurfaceShaderEffect::ParameterInfo makeParam(const QString& id, const QString& type, const QVariant& def)
{
    SurfaceShaderEffect::ParameterInfo p;
    p.id = id;
    p.name = id;
    p.type = type;
    p.defaultValue = def;
    return p;
}

SurfaceShaderEffect makeEffect()
{
    SurfaceShaderEffect e;
    e.id = QStringLiteral("border");
    e.name = QStringLiteral("Border");
    e.fragmentShaderPath = QStringLiteral("/tmp/border/effect.frag");
    e.paddingParam = QStringLiteral("outerMargin");
    e.parameters = {
        makeParam(QStringLiteral("borderWidth"), QStringLiteral("float"), 2.0),
        makeParam(QStringLiteral("cornerRadius"), QStringLiteral("float"), 8.0),
        makeParam(QStringLiteral("outerMargin"), QStringLiteral("float"), 12.0),
        makeParam(QStringLiteral("hideWhenMaximized"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useWindowAccent"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useThemeNeutral"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useSystemAccent"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useThemeTint"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("activeColor"), QStringLiteral("color"), QColor(0x11, 0x22, 0x33, 0xff)),
        makeParam(QStringLiteral("inactiveColor"), QStringLiteral("color"), QColor(0x44, 0x55, 0x66, 0xaa)),
        makeParam(QStringLiteral("glowColor"), QStringLiteral("color"), QColor(0x77, 0x88, 0x99, 0x80)),
        makeParam(QStringLiteral("shadowColor"), QStringLiteral("color"), QColor(0x00, 0x00, 0x00, 0x66)),
    };
    return e;
}

void writePackToDisk(const QString& rootDir, const QString& packId, bool declaresRoundBottom, bool defaultRoundBottom)
{
    const QString packDir = rootDir + QLatin1Char('/') + packId;
    QDir().mkpath(packDir);

    QFile frag(packDir + QStringLiteral("/effect.frag"));
    if (frag.open(QIODevice::WriteOnly)) {
        frag.write("vec4 pSurface(vec2 uv) { return vec4(1.0); }\n");
        frag.close();
    }

    QJsonArray params;
    QJsonObject p1;
    p1.insert(QLatin1String("id"), QStringLiteral("borderWidth"));
    p1.insert(QLatin1String("type"), QStringLiteral("float"));
    p1.insert(QLatin1String("default"), 2.0);
    params.append(p1);
    if (declaresRoundBottom) {
        QJsonObject p2;
        p2.insert(QLatin1String("id"), QStringLiteral("roundBottomCorners"));
        p2.insert(QLatin1String("type"), QStringLiteral("bool"));
        p2.insert(QLatin1String("default"), defaultRoundBottom);
        params.append(p2);
    }

    QJsonObject meta;
    meta.insert(QLatin1String("id"), packId);
    meta.insert(QLatin1String("name"), packId);
    meta.insert(QLatin1String("fragmentShader"), QStringLiteral("effect.frag"));
    meta.insert(QLatin1String("parameters"), params);

    QFile mf(packDir + QStringLiteral("/metadata.json"));
    if (mf.open(QIODevice::WriteOnly)) {
        mf.write(QJsonDocument(meta).toJson(QJsonDocument::Compact));
        mf.close();
    }
}

} // namespace

class TestSurfaceDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphorsurfaceshaders.*.debug=false\n"
                           "phosphorsurfaceshaders.*.info=false"));
    }

    void cleanup()
    {
        resetDecorationSurfaces();
    }

    void uniformProfileFillRestoresCorruptedMatrix()
    {
        SurfaceUniformProfile profile;
        // Simulate a host writing a custom matrix through mutableData() before
        // the next fill().
        std::memset(profile.mutableData(), 0x7f, 64);

        PhosphorShaders::UboFrameState state;
        state.yUpInNDC = true;
        state.qtOpacity = 0.5f;
        state.backdropRect[0] = 0.25f;
        state.backdropRect[1] = 0.5f;
        state.backdropRect[2] = 0.75f;
        state.backdropRect[3] = 1.0f;
        state.customParams[7][3] = 42.0f;
        state.customColors[15][2] = 0.75f;

        profile.fill(state);
        const auto* u = static_cast<const SurfaceUniforms*>(profile.data());
        QCOMPARE(u->qt_Matrix[0], 1.0f);
        QCOMPARE(u->qt_Matrix[1], 0.0f);
        QCOMPARE(u->qt_Matrix[5], -1.0f);
        QCOMPARE(u->qt_Matrix[10], 1.0f);
        QCOMPARE(u->qt_Matrix[15], 1.0f);
        QCOMPARE(u->uBackdropRect[2], 0.75f);
        QCOMPARE(u->customParams[7][3], 42.0f);
        QCOMPARE(u->customColors[15][2], 0.75f);

        state.yUpInNDC = false;
        profile.fill(state);
        QCOMPARE(u->qt_Matrix[5], 1.0f);
    }

    void registryPackHandleMatchesEffectAndSurvivesRefresh()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writePackToDisk(dir.path(), QStringLiteral("border"), true, true);

        SurfaceShaderRegistry registry;
        registry.addSearchPath(dir.path(), PhosphorFsLoader::LiveReload::Off);

        const auto missing = registry.pack(QStringLiteral("missing"));
        QVERIFY(!missing);

        const auto handle = registry.pack(QStringLiteral("border"));
        QVERIFY(handle != nullptr);
        QCOMPARE(handle->effect(), registry.effect(QStringLiteral("border")));

        // Remove the pack on disk and refresh. The previously borrowed handle
        // keeps its immutable effect alive.
        QVERIFY(QDir(dir.path() + QStringLiteral("/border")).removeRecursively());
        registry.refresh();
        QVERIFY(!registry.hasEffect(QStringLiteral("border")));
        QCOMPARE(handle->effect().id, QStringLiteral("border"));
    }

    void pathTraversalFastPathAndEdgeCases()
    {
        SurfaceShaderEffect effect = makeEffect();
        effect.sourceDir.clear(); // exercise in-memory pathHasNoTraversalSegments

        // Safe filename containing ".." inside a segment name must pass.
        {
            const QVariantMap out = SurfaceShaderRegistry::translateSurfaceParams(
                effect,
                QVariantMap{{QStringLiteral("uTexture1"), QStringLiteral("textures/foo..bar.png")},
                            {QStringLiteral("uTexture1_wrap"), QStringLiteral("repeat")}});
            QCOMPARE(out.value(QStringLiteral("uTexture1")).toString(), QStringLiteral("textures/foo..bar.png"));
            QCOMPARE(out.value(QStringLiteral("uTexture1_wrap")).toString(), QStringLiteral("repeat"));
        }

        // Safe relative path with internal ".." collapsed by QDir::cleanPath.
        {
            const QVariantMap out = SurfaceShaderRegistry::translateSurfaceParams(
                effect, QVariantMap{{QStringLiteral("uTexture1"), QStringLiteral("dir/sub/../safe.png")}});
            QCOMPARE(out.value(QStringLiteral("uTexture1")).toString(), QStringLiteral("dir/sub/../safe.png"));
        }

        // POSIX and Windows traversal escapes must be rejected together with wrap.
        for (const QString& badPath :
             {QStringLiteral(".."), QStringLiteral("../evil.png"), QStringLiteral("dir/../../evil.png"),
              QStringLiteral("..\\evil.png"), QStringLiteral("a\\..\\..\\evil.png")}) {
            const QVariantMap out = SurfaceShaderRegistry::translateSurfaceParams(
                effect,
                QVariantMap{{QStringLiteral("uTexture1"), badPath},
                            {QStringLiteral("uTexture1_wrap"), QStringLiteral("mirror")}});
            QVERIFY2(!out.contains(QStringLiteral("uTexture1")), qUtf8Printable(badPath));
            QVERIFY2(!out.contains(QStringLiteral("uTexture1_wrap")), qUtf8Printable(badPath));
        }
    }

    void surfaceRegistrySubtreeBoundariesAndDotPathValidation()
    {
        registerDecorationSurfaces({
            {QStringLiteral("window.tiled"), false, false},
            {QStringLiteral("custom"), false, true},
            // Malformed paths must be ignored.
            {QString(), true, true},
            {QStringLiteral("."), true, true},
            {QStringLiteral(".leading"), true, true},
            {QStringLiteral("trailing."), true, true},
            {QStringLiteral("double..dot"), true, true},
        });

        QVERIFY(!decorationPathIsBaselineIsolated(QString()));
        QVERIFY(decorationPathIsBaselineIsolated(QStringLiteral("shell")));
        QVERIFY(decorationPathIsBaselineIsolated(QStringLiteral("shell.panel")));
        QVERIFY(!decorationPathIsBaselineIsolated(QStringLiteral("shellfish")));
        QVERIFY(decorationPathIsBaselineIsolated(QStringLiteral("pointer")));
        QVERIFY(decorationPathIsBaselineIsolated(QStringLiteral("pointer.ring")));
        QVERIFY(!decorationPathIsBaselineIsolated(QStringLiteral("pointerX")));

        QVERIFY(!decorationSurfaceSupported(QString()));
        QVERIFY(decorationSurfaceSupported(QStringLiteral("window")));
        QVERIFY(decorationSurfaceSupported(QStringLiteral("window.tiled")));
        QVERIFY(decorationSurfaceSupported(QStringLiteral("custom")));
        QVERIFY(decorationSurfaceSupported(QStringLiteral("custom.a.b")));
        QVERIFY(!decorationSurfaceSupported(QStringLiteral("customX")));
        QVERIFY(!decorationSurfaceSupported(QStringLiteral("double..dot")));
    }

    void profileTreeDeepPathSpillAndMalformedPaths()
    {
        DecorationProfileTree tree;
        DecorationProfile base;
        base.chain = QStringList{QStringLiteral("base")};
        tree.setBaseline(base);

        // 10-segment path spills QVarLengthArray<qsizetype, 8> onto the heap.
        DecorationProfile lvl1;
        lvl1.disabledPacks = QStringList{QStringLiteral("p1")};
        tree.setOverride(QStringLiteral("a"), lvl1);
        DecorationProfile lvl5;
        lvl5.chain = QStringList{QStringLiteral("mid")};
        tree.setOverride(QStringLiteral("a.b.c.d.e"), lvl5);
        DecorationProfile lvl10;
        lvl10.parameters = QVariantMap{{QStringLiteral("mid"), QVariantMap{{QStringLiteral("v"), 7}}}};
        const QString deepPath = QStringLiteral("a.b.c.d.e.f.g.h.i.j");
        tree.setOverride(deepPath, lvl10);

        const DecorationProfile resolved = tree.resolve(deepPath);
        QCOMPARE(resolved.effectiveChain(), QStringList{QStringLiteral("mid")});
        QCOMPARE(resolved.effectiveDisabledPacks(), QStringList{QStringLiteral("p1")});
        QCOMPARE(resolved.effectiveParameters().value(QStringLiteral("mid")).toMap().value(QStringLiteral("v")).toInt(),
                 7);

        // Leading-dot path matches only itself (never empty string).
        DecorationProfile dotProfile;
        dotProfile.chain = QStringList{QStringLiteral("dot")};
        tree.setOverride(QStringLiteral(".leading"), dotProfile);
        QCOMPARE(tree.resolve(QStringLiteral(".leading")).effectiveChain(), QStringList{QStringLiteral("dot")});

        // withSeedDefaults over a deep >8-segment path with a per-pack preset pin.
        DecorationProfile userPin;
        userPin.presetIds =
            QVariantMap{{QStringLiteral("glow"), QStringLiteral("vivid")}, {QStringLiteral("border"), QString()}};
        DecorationProfileTree userTree;
        userTree.setOverride(QStringLiteral("a.b.c.d.e"), userPin);

        DecorationProfileTree seedTree;
        DecorationProfile seedLeaf;
        seedLeaf.chain = QStringList{QStringLiteral("border"), QStringLiteral("glow")};
        seedLeaf.parameters = QVariantMap{
            {QStringLiteral("border"), QVariantMap{{QStringLiteral("borderWidth"), 2.0}}},
            {QStringLiteral("glow"), QVariantMap{{QStringLiteral("glowSize"), 10.0}}},
        };
        seedTree.setOverride(deepPath, seedLeaf);

        const DecorationProfileTree merged = userTree.withSeedDefaults(seedTree);
        const DecorationProfile leaf = merged.directOverride(deepPath);
        QVERIFY(leaf.parameters.has_value());
        QVERIFY(leaf.parameters->contains(QStringLiteral("border")));
        QVERIFY(!leaf.parameters->contains(QStringLiteral("glow")));
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_SURFACE_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        registerDecorationSurfaces({
            {QStringLiteral("window.tiled"), false, false},
            {QStringLiteral("custom"), false, true},
        });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writePackToDisk(dir.path(), QStringLiteral("border"), true, true);
        SurfaceShaderRegistry registry;
        registry.addSearchPath(dir.path(), PhosphorFsLoader::LiveReload::Off);
        QVERIFY(registry.hasEffect(QStringLiteral("border")));

        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and Qt/C malloc inside libPhosphorSurface.so are intercepted.
        {
            ScopedAllocCounter probeNew;
            SurfaceShaderRegistry tempReg;
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorSurface.so");
            QVERIFY(!tempReg.hasEffect(QStringLiteral("none")));
        }
        {
            const SurfaceShaderEffect e = makeEffect();
            ScopedAllocCounter probeMalloc;
            const QString preamble = SurfaceShaderRegistry::paramPreamble(e);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorSurface.so");
            QVERIFY(!preamble.isEmpty());
        }

        // Pre-warm static locals once before measuring steady-state zero-alloc.
        SurfaceUniformProfile profile;
        PhosphorShaders::UboFrameState state;
        state.yUpInNDC = true;
        state.surfaceSize[0] = 800.0f;
        state.surfaceSize[1] = 600.0f;
        profile.fill(state);

        const SurfaceShaderEffect effect = makeEffect();
        QVariantMap friendly{
            {QStringLiteral("borderWidth"), 3.0},
            {QStringLiteral("outerMargin"), 14.0},
        };
        const SurfaceThemeColors theme{QColor(1, 2, 3), QColor(4, 5, 6), QColor(7, 8, 9), QColor(10, 11, 12), QColor()};
        resolveThemeParamColors(effect, friendly, theme);
        QVERIFY(resolveWindowStateParams(effect, friendly, true, false));
        QCOMPARE(paddingRequest(effect, friendly), 14.0);

        const QString winPath = QStringLiteral("window.tiled");
        const QString deepWinPath = QStringLiteral("window.tiled.active");
        const QString shellPath = QStringLiteral("shell.panel");
        const QString openPath = QStringLiteral("custom.card");
        const QString osdPath = QStringLiteral("osd");
        const QString borderId = QStringLiteral("border");
        const QStringList chain{borderId};
        const QVariantMap emptyAllPackParams;

        QVERIFY(!decorationPathIsBaselineIsolated(winPath));
        QVERIFY(decorationPathIsBaselineIsolated(shellPath));
        QVERIFY(decorationSurfaceSupported(openPath));
        QVERIFY(chainRoundBottomCorners(registry, chain, emptyAllPackParams).toBool());

        DecorationProfileTree noOverridesTree;
        DecorationProfile base;
        base.chain = QStringList{borderId};
        noOverridesTree.setBaseline(base);
        QCOMPARE(noOverridesTree.resolve(winPath).effectiveChain(), QStringList{borderId});

        DecorationProfileTree multiSegTree;
        multiSegTree.setBaseline(base);
        DecorationProfile winOverride;
        winOverride.disabledPacks = QStringList{QStringLiteral("glow")};
        multiSegTree.setOverride(QStringLiteral("window"), winOverride);
        DecorationProfile tiledOverride;
        tiledOverride.chain = QStringList{borderId};
        multiSegTree.setOverride(winPath, tiledOverride);
        DecorationProfile osdOverride;
        osdOverride.chain = QStringList{borderId};
        multiSegTree.setOverride(osdPath, osdOverride);
        QCOMPARE(multiSegTree.resolve(deepWinPath).effectiveChain(), QStringList{borderId});
        QCOMPARE(multiSegTree.resolve(osdPath).effectiveChain(), QStringList{borderId});

        // 1. SurfaceUniformProfile::fill() + dirtyRegions()
        {
            PhosphorShaders::UboDirtyFlags flags;
            flags.sceneData = true;
            int regionCount = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                state.time = static_cast<float>(i) * 0.016f;
                profile.fill(state);
                regionCount += profile.dirtyRegions(flags).size();
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(regionCount, 128);
        }

        // 2. DecorationSurfaceRegistry queries
        {
            int hits = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                hits += decorationPathIsBaselineIsolated(winPath) ? 1 : 0;
                hits += decorationPathIsBaselineIsolated(shellPath) ? 1 : 0;
                hits += decorationSurfaceSupported(winPath) ? 1 : 0;
                hits += decorationSurfaceSupported(openPath) ? 1 : 0;
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(hits, 192);
        }

        // 3. DecorationProfileTree::resolve() (no overrides, single-segment,
        // and multi-segment ancestor walk)
        {
            qsizetype chainCount = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 32; ++i) {
                chainCount += noOverridesTree.resolve(winPath).effectiveChain().size();
                chainCount += multiSegTree.resolve(osdPath).effectiveChain().size();
                chainCount += multiSegTree.resolve(deepWinPath).effectiveChain().size();
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(chainCount, qsizetype(96));
        }

        // 4. resolveThemeParamColors (no active theme flags), resolveWindowStateParams
        // (no mutation), paddingRequest
        {
            int kept = 0;
            double padSum = 0.0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 32; ++i) {
                resolveThemeParamColors(effect, friendly, theme);
                kept += resolveWindowStateParams(effect, friendly, true, false) ? 1 : 0;
                padSum += paddingRequest(effect, friendly);
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(kept, 32);
            QCOMPARE(padSum, 32.0 * 14.0);
        }

        // 5. SurfaceShaderRegistry::pack() & chainRoundBottomCorners() (empty overrides)
        {
            int validPacks = 0;
            int roundVotes = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 32; ++i) {
                const auto p = registry.pack(borderId);
                validPacks += (p != nullptr) ? 1 : 0;
                roundVotes += chainRoundBottomCorners(registry, chain, emptyAllPackParams).toBool() ? 1 : 0;
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(validPacks, 32);
            QCOMPARE(roundVotes, 32);
        }
#endif
    }
};

QTEST_GUILESS_MAIN(TestSurfaceDoD)
#include "test_surface_dod.moc"
