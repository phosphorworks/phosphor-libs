// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "TestClock.h"

#include <PhosphorAnimation/AnimatedValue.h>
#include <PhosphorAnimation/AnimationController.h>
#include <PhosphorAnimation/AnimationShaderEffect.h>
#include <PhosphorAnimation/AnimationShaderRegistry.h>
#include <PhosphorAnimation/Easing.h>
#include <PhosphorAnimation/PhosphorProfileRegistry.h>
#include <PhosphorAnimation/Profile.h>
#include <PhosphorAnimation/ProfilePaths.h>
#include <PhosphorAnimation/ProfileTree.h>
#include <PhosphorAnimation/ShaderProfile.h>
#include <PhosphorAnimation/ShaderProfileTree.h>
#include <PhosphorAnimation/Spring.h>
#include <PhosphorAnimation/SurfaceAnimator.h>

#include <PhosphorLayer/Role.h>
#include <PhosphorShellPatterns/Patterns.h>

#include <QColor>
#include <QObject>
#include <QRectF>
#include <QString>
#include <QTest>
#include <QVariantMap>

#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>

#if defined(__linux__) && !defined(Q_MOC_RUN) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)       \
    && !defined(__SANITIZE_MEMORY__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)          \
    && !__has_feature(leak_sanitizer)
#define PHOSPHOR_ANIMATION_ALLOC_INTERPOSE 1
#endif
#else
#define PHOSPHOR_ANIMATION_ALLOC_INTERPOSE 1
#endif
#endif

#if defined(PHOSPHOR_ANIMATION_ALLOC_INTERPOSE)
#include <dlfcn.h>

namespace {

using MallocFn = void* (*)(size_t);
using CallocFn = void* (*)(size_t, size_t);
using ReallocFn = void* (*)(void*, size_t);
using FreeFn = void (*)(void*);
using PosixMemalignFn = int (*)(void**, size_t, size_t);
using AlignedAllocFn = void* (*)(size_t, size_t);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;

std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

alignas(std::max_align_t) unsigned char g_bootstrapBuf[65536];
std::atomic<size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
    return addr >= base && addr < base + sizeof(g_bootstrapBuf);
}

void* bootstrapAlloc(size_t size, size_t align = alignof(std::max_align_t)) noexcept
{
    if (align == 0 || (align & (align - 1)) != 0) {
        return nullptr;
    }
    if (align < alignof(std::max_align_t)) {
        align = alignof(std::max_align_t);
    }
    if (size == 0) {
        size = 1;
    }
    const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
    size_t cur = g_bootstrapOffset.load(std::memory_order_relaxed);
    for (;;) {
        const uintptr_t addr = base + cur;
        const size_t mask = align - 1;
        if (addr > UINTPTR_MAX - mask) {
            return nullptr;
        }
        const uintptr_t alignedAddr = (addr + mask) & ~static_cast<uintptr_t>(mask);
        const size_t alignedOffset = static_cast<size_t>(alignedAddr - base);
        if (alignedOffset > sizeof(g_bootstrapBuf) || size > sizeof(g_bootstrapBuf) - alignedOffset) {
            return nullptr;
        }
        const size_t next = alignedOffset + size;
        if (g_bootstrapOffset.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return g_bootstrapBuf + alignedOffset;
        }
    }
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
        return;
    }
    if (t_resolving) {
        return;
    }
    t_resolving = true;
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        g_realMalloc = reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc"));
        g_realCalloc = reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc"));
        g_realRealloc = reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree || !g_realPosixMemalign
            || !g_realAlignedAlloc) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
    t_resolving = false;
}

thread_local int t_countingDepth = 0;
thread_local uint64_t t_allocCount = 0;

void recordAlloc() noexcept
{
    if (t_countingDepth > 0) {
        ++t_allocCount;
    }
}

} // namespace

extern "C" {

void* malloc(size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realMalloc(size);
}

void* calloc(size_t nmemb, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > std::numeric_limits<size_t>::max() / nmemb) {
                errno = ENOMEM;
                return nullptr;
            }
            const size_t total = nmemb * size;
            void* ptr = bootstrapAlloc(total);
            if (ptr) {
                std::memset(ptr, 0, total);
            }
            return ptr;
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realCalloc(nmemb, size);
}

void* realloc(void* ptr, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* next = bootstrapAlloc(size);
            if (next && ptr && size > 0) {
                const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
                const auto addr = reinterpret_cast<uintptr_t>(ptr);
                const size_t avail = (base + sizeof(g_bootstrapBuf)) - addr;
                std::memcpy(next, ptr, size < avail ? size : avail);
            }
            return next;
        }
        resolveAllocators();
    }
    if (isBootstrapPtr(ptr)) {
        void* next = g_realMalloc(size);
        if (next && size > 0) {
            const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
            const auto addr = reinterpret_cast<uintptr_t>(ptr);
            const size_t avail = (base + sizeof(g_bootstrapBuf)) - addr;
            std::memcpy(next, ptr, size < avail ? size : avail);
        }
        recordAlloc();
        return next;
    }
    recordAlloc();
    return g_realRealloc(ptr, size);
}

void free(void* ptr)
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    g_realFree(ptr);
}

int posix_memalign(void** memptr, size_t alignment, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* ptr = bootstrapAlloc(size, alignment);
            if (!ptr) {
                return ENOMEM;
            }
            *memptr = ptr;
            return 0;
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realPosixMemalign(memptr, alignment, size);
}

void* aligned_alloc(size_t alignment, size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size, alignment);
        }
        resolveAllocators();
    }
    recordAlloc();
    return g_realAlignedAlloc(alignment, size);
}

} // extern "C"

namespace {

struct ScopedAllocCounter
{
    uint64_t startCount = 0;

    ScopedAllocCounter() noexcept
    {
        resolveAllocators();
        startCount = t_allocCount;
        ++t_countingDepth;
    }

    ~ScopedAllocCounter() noexcept
    {
        --t_countingDepth;
    }

    uint64_t allocations() const noexcept
    {
        return t_allocCount - startCount;
    }
};

} // namespace
#else
namespace {
struct ScopedAllocCounter
{
    uint64_t allocations() const noexcept
    {
        return 0;
    }
};
} // namespace
#endif

using namespace PhosphorAnimation;
using namespace PhosphorAnimationShaders;
using namespace PhosphorAnimationLayer;
using PhosphorAnimation::Testing::TestClock;

namespace {

class DodController final : public AnimationController<int>
{
public:
    mutable int repaints = 0;
    int started = 0;
    int completed = 0;
    int replaced = 0;
    int reaped = 0;

protected:
    void onAnimationStarted(int, const AnimatedValue<QRectF>&) override
    {
        ++started;
    }
    void onAnimationComplete(int, const AnimatedValue<QRectF>&) override
    {
        ++completed;
    }
    void onAnimationReplaced(int, const AnimatedValue<QRectF>&) override
    {
        ++replaced;
    }
    void onAnimationReaped(int, const AnimatedValue<QRectF>&) override
    {
        ++reaped;
    }
    void onRepaintNeeded(int, const QRectF&) const override
    {
        ++repaints;
    }
};

} // namespace

class TestPhosphorAnimationDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void animationController_steadyStateZeroAllocations()
    {
        TestClock clock;
        DodController c;
        c.setClock(&clock);
        c.setCurve(std::make_shared<const Spring>(Spring::snappy()));

        // Warm up one full batch of 32 animations to populate slot page and flat lookup.
        for (int i = 1; i <= 32; ++i) {
            QVERIFY(c.startAnimation(i, QRectF(0, 0, 200, 150), QRectF(400, 300, 500, 350)));
        }
        QCOMPARE(c.reapAllAnimations(), 32);

        const QRectF region(100, 100, 400, 400);
        ScopedAllocCounter counter;
        for (int cycle = 0; cycle < 4; ++cycle) {
            for (int i = 1; i <= 32; ++i) {
                QVERIFY(c.startAnimation(i + cycle * 100, QRectF(0, i * 10.0, 200, 150),
                                         QRectF(400, i * 10.0 + 150.0, 500, 350)));
            }
            for (int t = 0; t < 5; ++t) {
                clock.advanceMs(16.0);
                c.advanceAnimations();
                c.scheduleRepaints();
                QVERIFY(c.hasAnimationsIntersecting(region));
            }
            // Retarget a few handles mid-flight.
            QVERIFY(c.retarget(1 + cycle * 100, QRectF(800, 200, 400, 300)));
            QVERIFY(c.retarget(16 + cycle * 100, QRectF(900, 250, 450, 320)));
            // Displace in place preserves pointer stability.
            const AnimatedValue<QRectF>* before = c.animationFor(5 + cycle * 100);
            QVERIFY(before != nullptr);
            QVERIFY(c.startAnimation(5 + cycle * 100, QRectF(10, 10, 100, 100), QRectF(600, 400, 300, 200)));
            QCOMPARE(c.animationFor(5 + cycle * 100), before);

            QCOMPARE(c.reapAllAnimations(), 32);
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void animationController_lookupBackwardShiftStress()
    {
        TestClock clock;
        DodController c;
        c.setClock(&clock);
        c.setCurve(std::make_shared<const Easing>());
        c.setDuration(500.0);

        // Insert 128 handles across multiple pages and lookup growths.
        for (int i = 0; i < 128; ++i) {
            QVERIFY(c.startAnimation(i * 17 + 3, QRectF(0, 0, 100, 100), QRectF(500, 300, 200, 200)));
        }
        // Delete every other handle (exercising backward-shift deletion heavily).
        for (int i = 0; i < 128; i += 2) {
            c.removeAnimation(i * 17 + 3);
        }
        for (int i = 0; i < 128; ++i) {
            QCOMPARE(c.hasAnimation(i * 17 + 3), (i % 2) == 1);
        }
        // Re-insert removed handles and confirm every handle resolves.
        for (int i = 0; i < 128; i += 2) {
            QVERIFY(c.startAnimation(i * 17 + 3, QRectF(0, 0, 100, 100), QRectF(600, 400, 250, 250)));
        }
        for (int i = 0; i < 128; ++i) {
            QVERIFY(c.hasAnimation(i * 17 + 3));
        }
        c.clear();
        QVERIFY(!c.hasActiveAnimations());
    }

    void animatedValue_cachedOvershootBoundsExactAndZeroAlloc()
    {
        TestClock clock;
        auto spring = std::make_shared<const Spring>(Spring::bouncy());
        MotionSpec<QRectF> spec;
        spec.clock = &clock;
        spec.profile.curve = spring;

        const QRectF from(20.0, 40.0, 300.0, 200.0);
        const QRectF to(520.0, 290.0, 700.0, 500.0);
        AnimatedValue<QRectF> anim;
        QVERIFY(anim.start(from, to, spec));

        // Reference brute-force 49-sample calculation.
        qreal refMinX = std::min(from.left(), to.left());
        qreal refMinY = std::min(from.top(), to.top());
        qreal refMaxX = std::max(from.right(), to.right());
        qreal refMaxY = std::max(from.bottom(), to.bottom());
        for (int i = 1; i < 50; ++i) {
            const qreal p = boundCurveProgress(spring->evaluate(qreal(i) / 50.0));
            const QRectF s = Interpolate<QRectF>::lerp(from, to, p);
            refMinX = std::min(refMinX, s.left());
            refMinY = std::min(refMinY, s.top());
            refMaxX = std::max(refMaxX, s.right());
            refMaxY = std::max(refMaxY, s.bottom());
        }
        const QRectF expected(refMinX, refMinY, refMaxX - refMinX, refMaxY - refMinY);

        ScopedAllocCounter counter;
        for (int i = 0; i < 64; ++i) {
            const QRectF b = anim.bounds();
            QCOMPARE(b, expected);
            clock.advanceMs(2.0);
            anim.advance();
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void profilePaths_parentPathViewZeroAlloc()
    {
        const QString deep = ProfilePaths::WindowOpen;
        ScopedAllocCounter counter;
        QStringView v1 = ProfilePaths::parentPathView(deep);
        QStringView v2 = ProfilePaths::parentPathView(v1);
        QStringView v3 = ProfilePaths::parentPathView(v2);
        QStringView v4 = ProfilePaths::parentPathView(v3);
        QCOMPARE(counter.allocations(), uint64_t{0});

        QCOMPARE(v1, QStringView(ProfilePaths::WindowAppearance));
        QCOMPARE(v2, QStringView(ProfilePaths::Window));
        QCOMPARE(v3, QStringView(ProfilePaths::Global));
        QVERIFY(v4.isEmpty());
        QVERIFY(ProfilePaths::parentPathView(QStringView()).isEmpty());
    }

    void profileTree_resolveZeroAllocations()
    {
        ProfileTree tree;
        Profile win;
        win.duration = 210.0;
        tree.setOverride(ProfilePaths::Window, win);

        Profile open;
        open.minDistance = 6;
        tree.setOverride(ProfilePaths::WindowOpen, open);

        // Prime defaultFallbackCurve() Meyers singleton once before counting.
        (void)tree.resolve(ProfilePaths::WindowOpen);

        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            const Profile p = tree.resolve(ProfilePaths::WindowOpen);
            QCOMPARE(p.effectiveDuration(), 210.0);
            QCOMPARE(p.effectiveMinDistance(), 6);
            const Profile p2 = tree.overlayChainOnto(ProfilePaths::WindowPlaceIn, win);
            QCOMPARE(p2.effectiveDuration(), 210.0);
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void shaderProfileTree_resolveZeroAllocations()
    {
        ShaderProfileTree tree;
        ShaderProfile base;
        base.effectId = QStringLiteral("fade");
        tree.setBaseline(base);

        ShaderProfile move;
        move.effectId = QStringLiteral("wobble");
        tree.setOverride(ProfilePaths::WindowMove, move);

        ShaderProfile shell;
        shell.effectId = QStringLiteral("popin");
        tree.setOverride(ProfilePaths::Shell, shell);

        ShaderProfile none;
        none.effectId = QString();
        tree.setOverride(ProfilePaths::WindowPlaceIn, none);

        // Prime function-local statics (shellPrefix) once before counting.
        (void)resolveShaderWithDefault(tree, ProfilePaths::ShellAppletPopupShow);
        (void)resolveShaderWithDefault(tree, ProfilePaths::WindowPlaceIn);

        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            QCOMPARE(resolveShaderWithDefault(tree, ProfilePaths::WindowOpen).effectiveEffectId(),
                     QStringLiteral("fade"));
            QCOMPARE(resolveShaderWithDefault(tree, ProfilePaths::WindowMove).effectiveEffectId(),
                     QStringLiteral("wobble"));
            QCOMPARE(resolveShaderWithDefault(tree, ProfilePaths::ShellAppletPopupShow).effectiveEffectId(),
                     QStringLiteral("popin"));
            QCOMPARE(resolveShaderWithDefault(tree, ProfilePaths::WindowPlaceIn).effectiveEffectId(), QString());
            QCOMPARE(resolveShaderWithDefault(tree, ProfilePaths::WindowPlaceOut).effectiveEffectId(),
                     QStringLiteral("fade"));
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void profileRegistry_resolveWithInheritanceZeroAllocations()
    {
        PhosphorProfileRegistry registry;
        registry.setLowPrecedenceOwnerTag(QStringLiteral("seeds"));

        Profile seed;
        seed.duration = 160.0;
        registry.registerProfile(ProfilePaths::Window, seed, QStringLiteral("seeds"));

        Profile user;
        user.duration = 250.0;
        registry.registerProfile(ProfilePaths::WindowAppearance, user);

        // Prime defaultFallbackCurve() once before counting.
        (void)registry.resolveWithInheritance(ProfilePaths::WindowOpen);

        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            QCOMPARE(registry.resolveWithInheritance(ProfilePaths::WindowOpen).effectiveDuration(), 250.0);
            QCOMPARE(registry.resolveWithInheritance(ProfilePaths::WindowPlaceIn).effectiveDuration(), 160.0);
            QCOMPARE(registry.resolveWithInheritance(ProfilePaths::WidgetPulseFast).effectiveDuration(),
                     Profile::DefaultDuration);
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void curveTryParse_zeroAllocations()
    {
        const QString bezier = QStringLiteral("0.33, 1.00, 0.68, 1.00");
        const QString elastic = QStringLiteral("elastic-out:1.35, 0.40");
        const QString bounce = QStringLiteral("bounce-in-out:1.5, 4");
        const QString springPrefixed = QStringLiteral("spring:14.0, 0.75");
        const QString springBare = QStringLiteral("12.0, 0.8");
        const QString bad = QStringLiteral("not-a-curve:1,2,3");

        // Prime logging categories (lcEasing, lcSpring) and elastic memo before counting.
        QVERIFY(Easing::tryParse(bezier).has_value());
        QVERIFY(Easing::tryParse(elastic).has_value());
        QVERIFY(Spring::tryParse(springPrefixed).has_value());
        QVERIFY(!Easing::tryParse(bad).has_value());
        QVERIFY(!Spring::tryParse(bad).has_value());

        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            const auto e1 = Easing::tryParse(bezier);
            QVERIFY(e1.has_value());
            QCOMPARE(e1->type, Easing::Type::CubicBezier);

            const auto e2 = Easing::tryParse(elastic);
            QVERIFY(e2.has_value());
            QCOMPARE(e2->type, Easing::Type::ElasticOut);

            const auto e3 = Easing::tryParse(bounce);
            QVERIFY(e3.has_value());
            QCOMPARE(e3->bounces, 4);

            const auto s1 = Spring::tryParse(springPrefixed);
            QVERIFY(s1.has_value());
            QCOMPARE(s1->omega, 14.0);

            const auto s2 = Spring::tryParse(springBare);
            QVERIFY(s2.has_value());
            QCOMPARE(s2->zeta, 0.8);

            QVERIFY(!Easing::tryParse(bad).has_value());
            QVERIFY(!Spring::tryParse(bad).has_value());
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void shaderEffect_equalitySetZeroAllocations()
    {
        AnimationShaderEffect a;
        a.id = QStringLiteral("fx");
        a.appliesTo = {ProfilePaths::EventClassGeometry, ProfilePaths::EventClassAppearance,
                       ProfilePaths::EventClassTab};

        AnimationShaderEffect b = a;
        b.appliesTo = {ProfilePaths::EventClassTab, ProfilePaths::EventClassGeometry,
                       ProfilePaths::EventClassAppearance};

        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            QVERIFY(a == b);
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }

    void surfaceAnimator_configForRoleZeroAllocations()
    {
        PhosphorProfileRegistry registry;
        SurfaceAnimator animator(registry);

        SurfaceAnimator::Config base;
        base.showProfile = QStringLiteral("osd.show");
        base.hideProfile = QStringLiteral("osd.hide");
        animator.registerConfigForRole(PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("app-osd")), base);

        SurfaceAnimator::Config locked;
        locked.showProfile = QStringLiteral("osd.locked.show");
        animator.registerConfigForRole(PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("app-osd-locked")),
                                       locked);

        const PhosphorLayer::Role query =
            PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("app-osd-locked-DP1-1"));

        ScopedAllocCounter counter;
        for (int i = 0; i < 32; ++i) {
            const auto cfg = animator.configForRole(query);
            QCOMPARE(cfg.showProfile, QStringLiteral("osd.locked.show"));
        }
        QCOMPARE(counter.allocations(), uint64_t{0});
    }
};

QTEST_GUILESS_MAIN(TestPhosphorAnimationDod)
#include "test_animation_dod.moc"
