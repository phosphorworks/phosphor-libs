// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShaders/CustomParamsKey.h>
#include <PhosphorShaders/ShaderEntryPoint.h>
#include <PhosphorShaders/ShaderIncludeResolver.h>
#include <PhosphorShaders/ShaderParamPreamble.h>
#include <PhosphorShaders/ShaderRegistry.h>

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#ifndef Q_MOC_RUN
#if defined(__SANITIZE_ADDRESS__)
#define PS_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PS_HAS_ASAN 1
#else
#define PS_HAS_ASAN 0
#endif
#else
#define PS_HAS_ASAN 0
#endif

#if !PS_HAS_ASAN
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
            void* fresh = bootstrapAlloc(size);
            if (fresh && ptr && isBootstrapPtr(ptr)) {
                const auto* srcBytes = static_cast<const unsigned char*>(ptr);
                auto* dstBytes = static_cast<unsigned char*>(fresh);
                const std::size_t avail = dstBytes > srcBytes
                    ? static_cast<std::size_t>(dstBytes - srcBytes)
                    : static_cast<std::size_t>((g_bootstrapPool + sizeof(g_bootstrapPool)) - srcBytes);
                std::memmove(dstBytes, srcBytes, size < avail ? size : avail);
            }
            return fresh;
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

__attribute__((visibility("default"), noinline)) void* operator new(std::size_t size, std::align_val_t align)
{
    if (t_countAllocs) {
        ++t_newCount;
    }
    const std::size_t alignment =
        static_cast<std::size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<std::size_t>(align);
    void* ptr = nullptr;
    if (posix_memalign(&ptr, alignment, size == 0 ? 1 : size) != 0 || !ptr) {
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

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::align_val_t) noexcept
{
    std::free(ptr);
}

__attribute__((visibility("default"), noinline)) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    std::free(ptr);
}
#endif
#endif // Q_MOC_RUN

class TestShadersDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void customParamsAndColorKeyTablesMatchExpectedStrings()
    {
        using namespace PhosphorShaders;
        static constexpr char kComps[4] = {'x', 'y', 'z', 'w'};
        for (int slot = 0; slot < CustomParams::kFlatSlotCount; ++slot) {
            const int vec = slot / 4;
            const char comp = kComps[slot % 4];
            const QString expectedKey = QStringLiteral("customParams%1_%2").arg(vec + 1).arg(QLatin1Char(comp));
            const QString expectedGlsl = QStringLiteral("customParams[%1].%2").arg(vec).arg(QLatin1Char(comp));
            QCOMPARE(CustomParams::slotKey(slot), expectedKey);
            QCOMPARE(CustomParams::slotKey(vec, comp), expectedKey);
            QCOMPARE(CustomParams::glslAccessor(slot), expectedGlsl);
        }
        QVERIFY(CustomParams::slotKey(-1).isEmpty());
        QVERIFY(CustomParams::slotKey(CustomParams::kFlatSlotCount).isEmpty());
        QVERIFY(CustomParams::slotKey(-1, 'x').isEmpty());
        QVERIFY(CustomParams::slotKey(CustomParams::kVecCount, 'x').isEmpty());
        QVERIFY(CustomParams::slotKey(0, 'q').isEmpty());
        QVERIFY(CustomParams::glslAccessor(-1).isEmpty());
        QVERIFY(CustomParams::glslAccessor(CustomParams::kFlatSlotCount).isEmpty());

        for (int c = 0; c < CustomColors::kColorCount; ++c) {
            QCOMPARE(CustomColors::colorKey(c), QStringLiteral("customColor%1").arg(c + 1));
            QCOMPARE(CustomColors::glslAccessor(c), QStringLiteral("customColors[%1]").arg(c));
        }
        QVERIFY(CustomColors::colorKey(-1).isEmpty());
        QVERIFY(CustomColors::colorKey(CustomColors::kColorCount).isEmpty());
        QVERIFY(CustomColors::glslAccessor(-1).isEmpty());
        QVERIFY(CustomColors::glslAccessor(CustomColors::kColorCount).isEmpty());
    }

    void buildParamPreambleBitmaskEdgeCases()
    {
        using PhosphorShaders::PreambleParam;
        QList<PreambleParam> params;
        // Reserve explicit slot 1 first, then auto-fill 0 and 2.
        params.append({QStringLiteral("explicit1"), PreambleParam::Pool::Scalar, 1});
        params.append({QStringLiteral("auto0"), PreambleParam::Pool::Scalar, -1});
        params.append({QStringLiteral("auto2"), PreambleParam::Pool::Scalar, -1});
        // Out-of-range explicit slot must skip safely without corrupting bitmask.
        params.append({QStringLiteral("oobScalar"), PreambleParam::Pool::Scalar, 99});
        params.append({QStringLiteral("oobColor"), PreambleParam::Pool::Color, 16});
        params.append({QStringLiteral("oobImage"), PreambleParam::Pool::Image, 4});
        // Invalid identifier.
        params.append({QStringLiteral("bad-id"), PreambleParam::Pool::Scalar, 5});
        // Exhaust image pool (4 valid + 1 overflow).
        for (int i = 0; i < 5; ++i) {
            params.append({QStringLiteral("img%1").arg(i), PreambleParam::Pool::Image, -1});
        }

        const QString out = PhosphorShaders::buildParamPreamble(params);
        QVERIFY(out.contains(QLatin1String("#define p_explicit1 customParams[0].y\n")));
        QVERIFY(out.contains(QLatin1String("#define p_auto0 customParams[0].x\n")));
        QVERIFY(out.contains(QLatin1String("#define p_auto2 customParams[0].z\n")));
        QVERIFY(out.contains(QLatin1String("// p: skipped \"oobScalar\" (slot out of range)\n")));
        QVERIFY(out.contains(QLatin1String("// p: skipped \"oobColor\" (slot out of range)\n")));
        QVERIFY(out.contains(QLatin1String("// p: skipped \"oobImage\" (slot out of range)\n")));
        QVERIFY(out.contains(QLatin1String("// p: skipped a parameter with an invalid identifier\n")));
        QVERIFY(out.contains(QLatin1String("#define p_img0 uTexture0\n")));
        QVERIFY(out.contains(QLatin1String("#define p_img3 uTexture3\n")));
        QVERIFY(out.contains(QLatin1String("// p: skipped \"img4\" (slot out of range)\n")));
    }

    void versionDirectiveAndKwinRewriteEdgeCases()
    {
        // BOM + multi-line block comment + line comment decoy + real directive.
        const QString src = QString(QChar(0xFEFF))
            + QStringLiteral("/* #version 300 es\n"
                             " * still comment */\n"
                             "// #version 140\n"
                             "/* ok */ #version 450 // trailing\n"
                             "void main() {}\n");
        const int endPos = PhosphorShaders::versionDirectiveEnd(src);
        QVERIFY(endPos > 0);
        QCOMPARE(src.at(endPos), QLatin1Char('\n'));

        // Unclosed block comment on the #version line must return -1.
        const QString unclosed = QStringLiteral("#version 450 /* never closed\nvoid main() {}\n");
        QCOMPARE(PhosphorShaders::versionDirectiveEnd(unclosed), -1);

        // Interleaved block comment inside #version token still matches (parity).
        const QString interleaved = QStringLiteral("#ver/*x*/sion 450\nvoid main() {}\n");
        QCOMPARE(PhosphorShaders::versionDirectiveEnd(interleaved), 17);

        // CRLF preservation in kwinDesktopDialect + spliceAfterVersion empty block strips BOM.
        const QString crlf = QString(QChar(0xFEFF)) + QStringLiteral("#version 450\r\nvoid main() {}\r\n");
        const QString stripped = PhosphorShaders::spliceAfterVersion(crlf, QString());
        QVERIFY(!stripped.startsWith(QChar(0xFEFF)));
        QCOMPARE(stripped, QStringLiteral("#version 450\r\nvoid main() {}\r\n"));

        const QString desktop =
            PhosphorShaders::kwinDesktopDialect(QStringLiteral("#version 450\r\nvoid main() {}\r\n"));
        QCOMPARE(desktop, QStringLiteral("#version 140\n\nvoid main() {}\r\n"));
    }

    void includeResolverDirectParserEdgeCases()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            QFile inc(dir.filePath(QStringLiteral("inc.glsl")));
            QVERIFY(inc.open(QIODevice::WriteOnly | QIODevice::Text));
            inc.write("float incVal() { return 1.0; }\n");
        }
        {
            QFile inc2(dir.filePath(QStringLiteral("inc2.glsl")));
            QVERIFY(inc2.open(QIODevice::WriteOnly | QIODevice::Text));
            inc2.write("float incVal2() { return 2.0; }\n");
        }

        // Line 3 anchors line 4 (0-based li=4) to source line 10.
        // Line 4 carries an overflowing integer and must be ignored.
        // Line 5 (#include "inc2.glsl") is then source line 11, so the resume
        // directive emitted after inc2.glsl must be line 12.
        const QString src = QStringLiteral(
                                "#version 450\n"
                                "  #include   \"inc.glsl\"  \n"
                                "#include \"")
            + QLatin1String(PhosphorShaders::ShaderIncludeResolver::GeneratedPreambleInclude)
            + QStringLiteral("\"\n"
                             "#line PHOSPHOR_LINE_0_10 0\n"
                             "#line PHOSPHOR_LINE_99999999999999999_1 0\n"
                             "#include \"inc2.glsl\"\n"
                             "void main() {}\n");
        QString err;
        QStringList included;
        const QString expanded =
            PhosphorShaders::ShaderIncludeResolver::expandIncludes(src, dir.path(), {}, &err, &included);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(included.size(), 2);
        QVERIFY(expanded.contains(QLatin1String("float incVal()")));
        QVERIFY(expanded.contains(QLatin1String("float incVal2()")));
        QVERIFY(expanded.contains(QLatin1String("// [include skipped: generated preamble]")));
        QVERIFY(expanded.contains(QLatin1String("#line PHOSPHOR_LINE_0_12 0")));

        // INT_MAX anchor before an include must clamp cleanly without signed overflow UB.
        const QString maxAnchorSrc = QStringLiteral(
            "#version 450\n"
            "#line PHOSPHOR_LINE_0_2147483647 0\n"
            "#include \"inc.glsl\"\n"
            "void main() {}\n");
        const QString maxExpanded =
            PhosphorShaders::ShaderIncludeResolver::expandIncludes(maxAnchorSrc, dir.path(), {}, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(maxExpanded.contains(QLatin1String("#line PHOSPHOR_LINE_0_2147483647 0")));

        // Absolute include rejected.
        const QString badAbs = QStringLiteral("#include \"/etc/passwd\"\n");
        const QString resAbs = PhosphorShaders::ShaderIncludeResolver::expandIncludes(badAbs, dir.path(), {}, &err);
        QVERIFY(resAbs.isEmpty());
        QVERIFY(err.contains(QLatin1String("Absolute include path")));
    }

    void entryPointScannerEdgeCases()
    {
        // Comment stripping: no slash returns unchanged, unterminated block comment preserves newlines.
        const QString plain = QStringLiteral("void main() { return; }\n");
        QCOMPARE(PhosphorShaders::stripGlslComments(plain), plain);
        const QString unterm = QStringLiteral("int a; /* line1\nline2\n");
        QCOMPARE(PhosphorShaders::stripGlslComments(unterm), QStringLiteral("int a; \n\n"));

        // definesMain variations.
        QVERIFY(PhosphorShaders::definesMain(QStringLiteral("void main() {}")));
        QVERIFY(PhosphorShaders::definesMain(QStringLiteral("void\nmain(\nvoid\n)\n{}")));
        QVERIFY(!PhosphorShaders::definesMain(QStringLiteral("void main();")));
        QVERIFY(!PhosphorShaders::definesMain(QStringLiteral("void main2() {}")));
        QVERIFY(!PhosphorShaders::definesMain(QStringLiteral("my_void main() {}")));
        QVERIFY(!PhosphorShaders::definesMain(QStringLiteral("void main(void_x) {}")));
        QVERIFY(!PhosphorShaders::definesMain(QStringLiteral("// void main() {}\n/* void main() {} */")));

        // definesFunction and composeEntryPoint companion requirements.
        const QString callOnly =
            QStringLiteral("vec4 f() { return pZone(uv); }\nvec4 pZone2(vec2 uv) { return vec4(0); }\n");
        QVERIFY(!PhosphorShaders::definesFunction(callOnly, QStringLiteral("pZone")));

        const QString onlyIn = QStringLiteral("vec4 pIn(\nvec2 uv\n) {\n return vec4(uv, 0, 1); }\n");
        const QList<PhosphorShaders::EntryCandidate> cands = {
            {QStringLiteral("pIn"), QStringLiteral("void main() { pIn(v); }"), {QStringLiteral("pOut")}},
            {QStringLiteral("pIn"), QStringLiteral("void main() { fallback(); }")},
        };
        const QString composed = PhosphorShaders::composeEntryPoint(onlyIn, cands);
        QVERIFY(composed.contains(QLatin1String("fallback()")));
        QVERIFY(!composed.contains(QLatin1String("pIn(v)")));
    }

    void zeroHeapAllocationsOnHotLookupsAndVersionScan()
    {
#if PS_HAS_ASAN
        QSKIP("Global allocator interposition is disabled under AddressSanitizer");
#else
        // Positive cross-DSO controls:
        // 1) ShaderRegistry construction allocates via operator new inside libPhosphorShaders.so.
        // 2) kwinDesktopDialect allocates output QString via QArrayData -> malloc inside libPhosphorShaders.so.
        const QString probeSrc = QStringLiteral("#version 450\nvoid main() {}\n");
        AllocCounts probeNew{};
        AllocCounts probeMalloc{};
        {
            ScopedAllocCounter newCounter;
            PhosphorShaders::ShaderRegistry probeReg;
            probeNew = newCounter.stop();

            ScopedAllocCounter mallocCounter;
            const QString probeOut = PhosphorShaders::kwinDesktopDialect(probeSrc);
            probeMalloc = mallocCounter.stop();
            QVERIFY(!probeOut.isEmpty());
        }
        QVERIFY2(probeNew.newCalls > 0U, "operator new interposition did not observe cross-DSO allocation");
        QVERIFY2(probeMalloc.mallocCalls > 0U, "malloc interposition did not observe cross-DSO Qt allocation");

        // Warm static QStringLiteral tables once.
        (void)PhosphorShaders::CustomParams::slotKey(0);
        (void)PhosphorShaders::CustomParams::glslAccessor(0);
        (void)PhosphorShaders::CustomColors::colorKey(0);
        (void)PhosphorShaders::CustomColors::glslAccessor(0);

        PhosphorShaders::ShaderRegistry::ParameterInfo scalarParam;
        scalarParam.type = QStringLiteral("float");
        scalarParam.slot = 5;
        PhosphorShaders::ShaderRegistry::ParameterInfo colorParam;
        colorParam.type = QStringLiteral("color");
        colorParam.slot = 3;
        PhosphorShaders::ShaderRegistry::ParameterInfo imgParam;
        imgParam.type = QStringLiteral("image");
        imgParam.slot = 2;
        (void)imgParam.uniformName();

        const QString versionSrc = QStringLiteral("/* header\n * comment */\n// line\n#version 450\nvoid main() {}\n");
        const QString noSlashSrc = QStringLiteral("void main() { fragColor = vec4(1.0); }\n");

        AllocCounts hotAllocs{};
        int versionEnd = -1;
        qsizetype totalLen = 0;
        QString u0;
        QString u1;
        QString u2;
        QString stripped;
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < PhosphorShaders::CustomParams::kFlatSlotCount; ++i) {
                totalLen += PhosphorShaders::CustomParams::slotKey(i).size();
                totalLen += PhosphorShaders::CustomParams::glslAccessor(i).size();
            }
            for (int i = 0; i < PhosphorShaders::CustomColors::kColorCount; ++i) {
                totalLen += PhosphorShaders::CustomColors::colorKey(i).size();
                totalLen += PhosphorShaders::CustomColors::glslAccessor(i).size();
            }
            u0 = scalarParam.uniformName();
            u1 = colorParam.uniformName();
            u2 = imgParam.uniformName();
            versionEnd = PhosphorShaders::versionDirectiveEnd(versionSrc);
            stripped = PhosphorShaders::stripGlslComments(noSlashSrc);
            totalLen += stripped.size();
            hotAllocs = counter.stop();
        }
        QVERIFY(totalLen > 0);
        QCOMPARE(u0, QStringLiteral("customParams2_y"));
        QCOMPARE(u1, QStringLiteral("customColor4"));
        QCOMPARE(u2, QStringLiteral("uTexture2"));
        QCOMPARE(stripped, noSlashSrc);
        QVERIFY(versionEnd > 0);
        QCOMPARE(hotAllocs.newCalls, static_cast<std::size_t>(0));
        QCOMPARE(hotAllocs.mallocCalls, static_cast<std::size_t>(0));
#endif
    }
};

QTEST_MAIN(TestShadersDod)
#include "test_shaders_dod.moc"
