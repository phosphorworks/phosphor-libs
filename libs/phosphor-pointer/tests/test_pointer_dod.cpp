// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPointer/PointerFrameState.h>
#include <PhosphorPointer/PointerHistory.h>
#include <PhosphorPointer/PointerShaderContract.h>
#include <PhosphorPointer/PointerShaderEffect.h>
#include <PhosphorPointer/PointerShaderRegistry.h>
#include <PhosphorPointer/PointerShaderUniforms.h>
#include <PhosphorPointer/PointerUniformExtension.h>

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineF>
#include <QPointF>
#include <QRectF>
#include <QRegularExpression>
#include <QVector2D>
#include <QVector4D>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <vector>

#ifndef Q_MOC_RUN
#if defined(__SANITIZE_ADDRESS__)
#define PP_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PP_HAS_ASAN 1
#else
#define PP_HAS_ASAN 0
#endif
#else
#define PP_HAS_ASAN 0
#endif

#if !PP_HAS_ASAN
#include <dlfcn.h>

namespace {

thread_local bool t_countAllocs = false;
thread_local bool t_inHook = false;
thread_local bool t_resolving = false;
thread_local uint64_t t_newCount = 0;
thread_local uint64_t t_mallocCount = 0;

using MallocFn = void* (*)(size_t);
using CallocFn = void* (*)(size_t, size_t);
using ReallocFn = void* (*)(void*, size_t);
using FreeFn = void (*)(void*);

std::atomic<MallocFn> g_realMalloc{nullptr};
std::atomic<CallocFn> g_realCalloc{nullptr};
std::atomic<ReallocFn> g_realRealloc{nullptr};
std::atomic<FreeFn> g_realFree{nullptr};
// 0 = uninitialized, 1 = resolving on one thread, 2 = ready.
std::atomic<int> g_initState{0};

alignas(16) unsigned char g_bootstrapPool[16384];
std::atomic<size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    const auto begin = reinterpret_cast<uintptr_t>(g_bootstrapPool);
    const auto end = begin + sizeof(g_bootstrapPool);
    return addr >= begin && addr < end;
}

void* bootstrapAlloc(size_t bytes) noexcept
{
    const size_t minBytes = bytes == 0 ? 16u : bytes;
    const size_t aligned = (minBytes + 15u) & ~size_t(15u);
    const size_t off = g_bootstrapOffset.fetch_add(aligned, std::memory_order_relaxed);
    if (off + aligned > sizeof(g_bootstrapPool)) {
        return nullptr;
    }
    return g_bootstrapPool + off;
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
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
        return;
    }
    if (t_resolving) {
        return;
    }
    while (g_initState.load(std::memory_order_acquire) != 2) { }
}

__attribute__((constructor(101))) void preResolveAllocators() noexcept
{
    resolveAllocators();
}

struct ScopedAllocCounter
{
    ScopedAllocCounter()
    {
        t_newCount = 0;
        t_mallocCount = 0;
        t_countAllocs = true;
    }
    ~ScopedAllocCounter()
    {
        t_countAllocs = false;
    }
    void stop()
    {
        t_countAllocs = false;
    }
    uint64_t newAllocs() const
    {
        return t_newCount;
    }
    uint64_t mallocAllocs() const
    {
        return t_mallocCount;
    }
    uint64_t totalAllocs() const
    {
        return t_newCount + t_mallocCount;
    }
};

} // namespace

#define PP_INTERPOSE_EXPORT __attribute__((visibility("default")))

extern "C" PP_INTERPOSE_EXPORT void* malloc(size_t size) noexcept
{
    if (t_resolving) {
        return bootstrapAlloc(size);
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const MallocFn realMalloc = g_realMalloc.load(std::memory_order_relaxed);
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_mallocCount;
        void* p = realMalloc(size);
        t_inHook = false;
        return p;
    }
    return realMalloc(size);
}

extern "C" PP_INTERPOSE_EXPORT void* calloc(size_t count, size_t size) noexcept
{
    if (t_resolving) {
        const size_t total = count * size;
        void* p = bootstrapAlloc(total);
        if (p) {
            std::memset(p, 0, total);
        }
        return p;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const CallocFn realCalloc = g_realCalloc.load(std::memory_order_relaxed);
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_mallocCount;
        void* p = realCalloc(count, size);
        t_inHook = false;
        return p;
    }
    return realCalloc(count, size);
}

extern "C" PP_INTERPOSE_EXPORT void* realloc(void* ptr, size_t size) noexcept
{
    if (t_resolving) {
        void* fresh = bootstrapAlloc(size);
        if (fresh && ptr && isBootstrapPtr(ptr)) {
            const auto* src = static_cast<const unsigned char*>(ptr);
            const auto* dst = static_cast<const unsigned char*>(fresh);
            const size_t avail = static_cast<size_t>(dst - src);
            std::memmove(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const MallocFn realMalloc = g_realMalloc.load(std::memory_order_relaxed);
    const ReallocFn realRealloc = g_realRealloc.load(std::memory_order_relaxed);
    if (isBootstrapPtr(ptr)) {
        void* fresh = realMalloc(size);
        if (fresh && size > 0) {
            const auto* src = static_cast<const unsigned char*>(ptr);
            const auto* end = g_bootstrapPool + sizeof(g_bootstrapPool);
            const size_t avail = static_cast<size_t>(end - src);
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_mallocCount;
        void* p = realRealloc(ptr, size);
        t_inHook = false;
        return p;
    }
    return realRealloc(ptr, size);
}

extern "C" PP_INTERPOSE_EXPORT void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr) || t_resolving) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const FreeFn realFree = g_realFree.load(std::memory_order_relaxed);
    realFree(ptr);
}

PP_INTERPOSE_EXPORT void* operator new(size_t size)
{
    if (t_resolving) {
        void* p = bootstrapAlloc(size == 0 ? 1 : size);
        if (!p) {
            std::abort();
        }
        return p;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        resolveAllocators();
    }
    const MallocFn realMalloc = g_realMalloc.load(std::memory_order_relaxed);
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_newCount;
        void* p = realMalloc(size == 0 ? 1 : size);
        t_inHook = false;
        if (!p) {
            std::abort();
        }
        return p;
    }
    void* p = realMalloc(size == 0 ? 1 : size);
    if (!p) {
        std::abort();
    }
    return p;
}

PP_INTERPOSE_EXPORT void* operator new[](size_t size)
{
    return ::operator new(size);
}

PP_INTERPOSE_EXPORT void* operator new(size_t size, std::align_val_t align)
{
    if (g_initState.load(std::memory_order_acquire) != 2 && !t_resolving) {
        resolveAllocators();
    }
    const size_t a = static_cast<size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<size_t>(align);
    void* p = nullptr;
    if (t_countAllocs && !t_inHook) {
        t_inHook = true;
        ++t_newCount;
        const int rc = posix_memalign(&p, a, size == 0 ? 1 : size);
        t_inHook = false;
        if (rc != 0 || !p) {
            std::abort();
        }
        return p;
    }
    if (posix_memalign(&p, a, size == 0 ? 1 : size) != 0 || !p) {
        std::abort();
    }
    return p;
}

PP_INTERPOSE_EXPORT void* operator new[](size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

PP_INTERPOSE_EXPORT void operator delete(void* ptr) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete[](void* ptr) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete(void* ptr, size_t) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete[](void* ptr, size_t) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete(void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete(void* ptr, size_t, std::align_val_t) noexcept
{
    free(ptr);
}

PP_INTERPOSE_EXPORT void operator delete[](void* ptr, size_t, std::align_val_t) noexcept
{
    free(ptr);
}
#endif // !PP_HAS_ASAN
#endif // Q_MOC_RUN

using namespace PhosphorPointerShaders;

namespace {

/// Independent uncached reference oracle for PointerHistory::filteredSpeed()
/// and damageRect() to pin exact equivalence across ring wraparound, rest
/// slots, in-interval refreshes, parks, and clock steps.
struct ReferenceHistoryOracle
{
    struct Sample
    {
        QPointF pos;
        qint64 timeMs = 0;
        qint64 anchorMs = 0;
        double speed = 0.0;
        bool motion = true;
        bool strokeStart = false;
    };

    std::array<Sample, PointerHistory::kCapacity> ring{};
    int head = 0;
    int count = 0;
    qint64 sampleIntervalMs = PointerHistory::kMinSampleGapMs;
    QPointF lastEventPos;
    qint64 lastEventMs = 0;
    double lastEventSpeed = 0.0;
    bool hasMotion = false;

    const Sample& sampleAt(int idx) const
    {
        return ring[static_cast<size_t>((head - idx + PointerHistory::kCapacity) % PointerHistory::kCapacity)];
    }

    static double secBetween(qint64 a, qint64 b)
    {
        return static_cast<double>(a - b) / 1000.0;
    }

    void notePointer(const QPointF& pos, qint64 nowMs)
    {
        const bool hasPrev = hasMotion;
        const QPointF prevPos = lastEventPos;
        const qint64 prevMs = lastEventMs;
        const qint64 dtMs = hasPrev ? nowMs - prevMs : 0;
        const bool clockStepped = hasPrev && dtMs < -PointerHistory::kVelocityHoldMs;
        const bool sameTick = hasPrev && dtMs <= 0 && !clockStepped;
        const bool strokeStart = !hasPrev || clockStepped || (!sameTick && dtMs >= PointerHistory::kVelocityHoldMs);

        auto scoreSpeed = [&]() -> double {
            if (!hasPrev || clockStepped) {
                return 0.0;
            }
            if (sameTick) {
                return lastEventSpeed;
            }
            const qint64 gap = nowMs - prevMs;
            if (gap <= 0 || gap >= PointerHistory::kVelocityHoldMs) {
                return 0.0;
            }
            const double dt = std::max(secBetween(nowMs, prevMs), PointerHistory::kVelocityMinDtSeconds);
            return QLineF(prevPos, pos).length() / dt;
        };

        auto accept = [&](double sp) {
            if (sameTick) {
                return;
            }
            lastEventPos = pos;
            lastEventMs = nowMs;
            lastEventSpeed = sp;
            hasMotion = true;
        };

        if (count > 0) {
            Sample& newest = ring[static_cast<size_t>(head)];
            const QPointF origin = hasPrev ? prevPos : newest.pos;
            const bool moved = QLineF(origin, pos).length() >= PointerHistory::kMinSampleDistancePx;
            const qint64 gapMs = nowMs - newest.anchorMs;
            if (!clockStepped && gapMs < sampleIntervalMs) {
                if (!moved) {
                    return;
                }
                const double sp = scoreSpeed();
                newest.pos = pos;
                newest.timeMs = std::max(newest.timeMs, nowMs);
                newest.speed = sp;
                newest.motion = true;
                newest.strokeStart = newest.strokeStart || strokeStart;
                accept(sp);
                return;
            }
            if (!moved) {
                head = (head + 1) % PointerHistory::kCapacity;
                ring[static_cast<size_t>(head)] = Sample{pos, nowMs, nowMs, 0.0, false, false};
                count = std::min(count + 1, PointerHistory::kCapacity);
                return;
            }
        }
        const double sp = scoreSpeed();
        head = count > 0 ? (head + 1) % PointerHistory::kCapacity : 0;
        ring[static_cast<size_t>(head)] = Sample{pos, nowMs, nowMs, sp, true, strokeStart};
        count = std::min(count + 1, PointerHistory::kCapacity);
        accept(sp);
    }

    double filteredSpeed() const
    {
        int newest = 0;
        while (newest < count && !sampleAt(newest).motion) {
            ++newest;
        }
        if (newest >= count) {
            return 0.0;
        }
        int oldest = newest;
        for (int i = newest; i < count; ++i) {
            if (!sampleAt(i).motion) {
                continue;
            }
            oldest = i;
            if (sampleAt(i).strokeStart) {
                break;
            }
        }
        int seed = oldest;
        if (seed > newest && sampleAt(seed).strokeStart && sampleAt(seed).speed <= 0.0) {
            for (int i = seed - 1; i >= newest; --i) {
                if (sampleAt(i).motion) {
                    seed = i;
                    break;
                }
            }
        }
        double filtered = sampleAt(seed).speed;
        qint64 prevMs = sampleAt(seed).timeMs;
        for (int i = seed - 1; i >= newest; --i) {
            if (!sampleAt(i).motion) {
                continue;
            }
            const double dt = std::max(secBetween(sampleAt(i).timeMs, prevMs), 0.0);
            const double a = 1.0 - std::exp(-dt / PointerHistory::kSpeedFilterTauSeconds);
            filtered = filtered * (1.0 - a) + sampleAt(i).speed * a;
            prevMs = sampleAt(i).timeMs;
        }
        return std::max(filtered, 0.0);
    }

    QRectF damageRect(double reachDevicePx, qint64 nowMs, double trailSeconds) const
    {
        if (!hasMotion || secBetween(nowMs, lastEventMs) >= trailSeconds) {
            return {};
        }
        bool any = false;
        double minX = 0.0;
        double minY = 0.0;
        double maxX = 0.0;
        double maxY = 0.0;
        std::array<QPointF, PointerHistory::kCapacity> live{};
        int liveCount = 0;
        for (int i = 0; i < count; ++i) {
            const Sample& s = sampleAt(i);
            if (secBetween(nowMs, s.timeMs) < trailSeconds) {
                if (!any) {
                    minX = maxX = s.pos.x();
                    minY = maxY = s.pos.y();
                    any = true;
                } else {
                    minX = std::min(minX, s.pos.x());
                    minY = std::min(minY, s.pos.y());
                    maxX = std::max(maxX, s.pos.x());
                    maxY = std::max(maxY, s.pos.y());
                }
                live[static_cast<size_t>(liveCount++)] = s.pos;
            }
        }
        if (!any) {
            return {};
        }
        double widestSpan = 0.0;
        for (int i = 0; i < liveCount; ++i) {
            const int last = std::min(i + 4, liveCount - 1);
            for (int j = i + 1; j <= last; ++j) {
                widestSpan =
                    std::max(widestSpan, QLineF(live[static_cast<size_t>(i)], live[static_cast<size_t>(j)]).length());
            }
        }
        const double curveAllowance = PointerShaderContract::kPointerCurveTension * (1.0 / 3.0) * widestSpan;
        const double r = std::max(0.0, reachDevicePx) + curveAllowance;
        return QRectF(QPointF(minX, minY), QPointF(maxX, maxY)).adjusted(-r, -r, r, r);
    }
};

} // namespace

class TestPointerDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    void perFramePathsAreZeroAllocation()
    {
#if PP_HAS_ASAN
        QSKIP("Allocator interposition is disabled under ASan");
#else
        // Positive control 1: cross-DSO operator new inside libPhosphorPointer.
        {
            ScopedAllocCounter probeNew;
            PointerShaderRegistry reg;
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorPointer");
            QVERIFY(reg.availableEffects().isEmpty());
        }

        // Positive control 2: cross-DSO Qt malloc inside libPhosphorPointer.
        {
            QJsonObject root;
            root[QLatin1String("id")] = QStringLiteral("probe");
            root[QLatin1String("fragmentShader")] = QStringLiteral("effect.frag");
            QJsonArray params;
            QJsonObject p;
            p[QLatin1String("id")] = QStringLiteral("size");
            p[QLatin1String("type")] = QStringLiteral("float");
            params.append(p);
            root[QLatin1String("parameters")] = params;
            const PointerShaderEffect eff = PointerShaderEffect::fromJson(root, QString(), false);

            ScopedAllocCounter probeMalloc;
            const QString preamble = PointerShaderRegistry::paramPreamble(eff);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO Qt malloc inside libPhosphorPointer");
            QVERIFY(preamble.contains(QLatin1String("p_size")));
        }

        PointerHistory history;
        history.setTrailSeconds(0.9);
        history.setSeedGenerator(12345);
        PointerUniformExtension ext;
        ext.setReachLogicalPx(48.0);
        alignas(16) char uboBuf[sizeof(PointerUniformsTail)]{};

        PointerFrameState state;
        QRectF damage;
        bool live = false;
        bool dirty = false;

        {
            ScopedAllocCounter counter;
            qint64 t = 1000;
            for (int i = 0; i < 48; ++i) {
                t += (i % 4 == 0) ? 5 : 30;
                const double x = 100.0 + static_cast<double>(i) * 14.0;
                const double y = 200.0 + static_cast<double>((i * 7) & 31);
                history.notePointer(QPointF(x, y), t);
            }
            history.noteButtons(Qt::LeftButton, Qt::NoButton, QPointF(600.0, 220.0), t + 2);
            live = history.isLive(t + 10, 0.9);
            state = history.frameState(t + 10, 2.0);
            const PointerFrameState steady = history.frameState(t + 18, 2.0);
            damage = history.damageRect(48.0, t + 18, 0.9);
            ext.apply(steady);
            dirty = ext.isDirty();
            ext.write(uboBuf, 0);
            ext.clearDirty();
            history.reset();
            counter.stop();

            QCOMPARE(counter.totalAllocs(), uint64_t{0});
        }

        QVERIFY(live);
        QCOMPARE(state.trailCount, PointerHistory::kCapacity);
        QVERIFY(state.filteredSpeed > 0.0);
        QVERIFY(damage.isValid() && damage.width() > 0.0 && damage.height() > 0.0);
        QVERIFY(dirty);
#endif
    }

    void filteredSpeedMatchesReferenceOracleAcrossWrapRestAndRefresh()
    {
        PointerHistory history;
        history.setTrailSeconds(0.9);
        ReferenceHistoryOracle oracle;
        oracle.sampleIntervalMs = history.sampleIntervalMs();

        struct Step
        {
            double x;
            double y;
            qint64 t;
        };
        std::vector<Step> steps;
        qint64 t = 1000;
        double x = 100.0;
        double y = 100.0;

        // 1) Initial stroke with mixed in-interval refreshes and appends, overflowing ring twice.
        for (int i = 0; i < 70; ++i) {
            if (i % 7 == 2) {
                // Sub-pixel drift inside interval.
                t += 5;
                x += 0.2;
            } else if (i % 7 == 3) {
                // In-interval refresh move.
                t += 10;
                x += 18.0;
                y += 5.0;
            } else if (i % 11 == 5) {
                // Stationary rest append past sample interval.
                t += 35;
            } else {
                t += 32;
                x += 12.0 + static_cast<double>(i % 5) * 4.0;
                y += static_cast<double>((i % 3) - 1) * 9.0;
            }
            steps.push_back({x, y, t});
        }

        // 2) Park (>= 100 ms), then short 3-sample stroke with unscored start.
        t += 200;
        x += 30.0;
        steps.push_back({x, y, t});
        t += 32;
        x += 50.0;
        steps.push_back({x, y, t});
        t += 32;
        x += 10.0;
        steps.push_back({x, y, t});

        // 3) Backwards clock step (> 100 ms back) followed by fresh motion.
        t -= 500;
        x += 25.0;
        steps.push_back({x, y, t});
        t += 35;
        x += 40.0;
        steps.push_back({x, y, t});

        // 4) Rest slots evicting the entire stroke.
        for (int i = 0; i < PointerHistory::kCapacity + 2; ++i) {
            t += 35;
            steps.push_back({x, y, t});
        }

        for (size_t idx = 0; idx < steps.size(); ++idx) {
            const Step& s = steps[idx];
            history.notePointer(QPointF(s.x, s.y), s.t);
            oracle.notePointer(QPointF(s.x, s.y), s.t);

            const PointerFrameState fs1 = history.frameState(s.t, 1.0);
            const PointerFrameState fs2 = history.frameState(s.t + 4, 1.0);
            const double expected = oracle.filteredSpeed();
            QVERIFY2(std::abs(fs1.filteredSpeed - expected) <= 1e-9,
                     qPrintable(QStringLiteral("Mismatch at step %1: got %2 expected %3")
                                    .arg(idx)
                                    .arg(fs1.filteredSpeed)
                                    .arg(expected)));
            QCOMPARE(fs2.filteredSpeed, fs1.filteredSpeed);

            const QRectF actualDmg = history.damageRect(48.0, s.t, 0.9);
            const QRectF expectedDmg = oracle.damageRect(48.0, s.t, 0.9);
            QCOMPARE(actualDmg.isNull(), expectedDmg.isNull());
            if (!expectedDmg.isNull()) {
                QVERIFY(std::abs(actualDmg.left() - expectedDmg.left()) <= 1e-9);
                QVERIFY(std::abs(actualDmg.top() - expectedDmg.top()) <= 1e-9);
                QVERIFY(std::abs(actualDmg.right() - expectedDmg.right()) <= 1e-9);
                QVERIFY(std::abs(actualDmg.bottom() - expectedDmg.bottom()) <= 1e-9);
            }
        }
    }

    void uniformExtensionTailZeroingAndDirtyDetection()
    {
        PointerUniformExtension ext;
        ext.clearDirty();

        // Populate 8 trail points.
        std::array<QVector4D, 8> eight{};
        for (int i = 0; i < 8; ++i) {
            eight[static_cast<size_t>(i)] = QVector4D(static_cast<float>(i + 1), 2.0f, 0.1f, 300.0f);
        }
        ext.setTrail(eight);
        QVERIFY(ext.isDirty());
        ext.clearDirty();

        // Re-applying identical trail leaves dirty false.
        ext.setTrail(eight);
        QVERIFY(!ext.isDirty());

        // Shrink to 2 points -> slots 2..7 must be zeroed in written UBO.
        ext.setTrail(std::span<const QVector4D>(eight.data(), 2));
        QVERIFY(ext.isDirty());
        PointerUniformsTail tail{};
        ext.write(reinterpret_cast<char*>(&tail), 0);
        QCOMPARE(tail.uPointerState[3], 2.0f);
        QCOMPARE(tail.uPointerTrail[1][0], 2.0f);
        for (int i = 2; i < PointerShaderContract::kMaxTrailPoints; ++i) {
            QCOMPARE(tail.uPointerTrail[i][0], 0.0f);
            QCOMPARE(tail.uPointerTrail[i][1], 0.0f);
            QCOMPARE(tail.uPointerTrail[i][2], 0.0f);
            QCOMPARE(tail.uPointerTrail[i][3], 0.0f);
        }

        // Shrinking to 0 points zeroes every slot in the UBO tail.
        ext.clearDirty();
        ext.setTrail({});
        QVERIFY(ext.isDirty());
        ext.write(reinterpret_cast<char*>(&tail), 0);
        QCOMPARE(tail.uPointerState[3], 0.0f);
        for (int i = 0; i < PointerShaderContract::kMaxTrailPoints; ++i) {
            QCOMPARE(tail.uPointerTrail[i][0], 0.0f);
            QCOMPARE(tail.uPointerTrail[i][1], 0.0f);
            QCOMPARE(tail.uPointerTrail[i][2], 0.0f);
            QCOMPARE(tail.uPointerTrail[i][3], 0.0f);
        }
    }

    void translatePointerParamsTraversalGuardAndTextureSlots()
    {
        QJsonObject root;
        root[QLatin1String("id")] = QStringLiteral("inmem_tex");
        root[QLatin1String("fragmentShader")] = QStringLiteral("effect.frag");
        QJsonArray textures;
        QJsonObject t0;
        t0[QLatin1String("path")] = QStringLiteral("assets/spark..v2.png");
        t0[QLatin1String("wrap")] = QStringLiteral("clamp");
        textures.append(t0);
        QJsonObject t1;
        t1[QLatin1String("path")] = QStringLiteral("../escape.png");
        t1[QLatin1String("wrap")] = QStringLiteral("repeat");
        textures.append(t1);
        QJsonObject t2;
        t2[QLatin1String("path")] = QStringLiteral("sub\\..\\escape_win.png");
        t2[QLatin1String("wrap")] = QStringLiteral("mirror");
        textures.append(t2);
        root[QLatin1String("textures")] = textures;

        const PointerShaderEffect eff = PointerShaderEffect::fromJson(root, QString(), false);

        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(QStringLiteral("in-memory default texture path.*escape")));
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(QStringLiteral("in-memory default texture path.*escape_win")));
        const QVariantMap translated = PointerShaderRegistry::translatePointerParams(eff, QVariantMap{});

        // Slot 1 contains ".." inside a filename, not a traversal segment -> allowed.
        QCOMPARE(translated.value(QStringLiteral("uTexture1")).toString(), QStringLiteral("assets/spark..v2.png"));
        QCOMPARE(translated.value(QStringLiteral("uTexture1_wrap")).toString(), QStringLiteral("clamp"));
        // Slots 2 and 3 have traversal segments -> rejected.
        QVERIFY(!translated.contains(QStringLiteral("uTexture2")));
        QVERIFY(!translated.contains(QStringLiteral("uTexture3")));
    }
};

QTEST_MAIN(TestPointerDod)
#include "test_pointer_dod.moc"
