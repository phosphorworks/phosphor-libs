// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorAnimation/SurfaceAnimator.h>

#include <PhosphorAnimation/AnimatedValue.h>
#include <PhosphorAnimation/AnimationShaderEffect.h>
#include <PhosphorAnimation/IMotionClock.h>

#include <QHash>
#include <QList>
#include <QLoggingCategory>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

QT_BEGIN_NAMESPACE
class QQuickItem;
QT_END_NAMESPACE

namespace PhosphorAnimation {
class PhosphorProfileRegistry;
}

namespace PhosphorAnimationShaders {
class AnimationShaderRegistry;
}

namespace PhosphorRendering {
class ShaderEffect;
}

namespace PhosphorLayer {
struct Role;
class Surface;
}

namespace PhosphorAnimationLayer {

Q_DECLARE_LOGGING_CATEGORY(lcSurfaceAnimator)

/// Driver tick interval. SteadyClock::refreshRate must agree so velocity-based
/// curves (Spring) sample at the timer cadence.
constexpr int kTickIntervalMs = 16;
constexpr qreal kRefreshRateHz = 1000.0 / kTickIntervalMs;

namespace internal {
/// Steady-clock IMotionClock independent of QQuickWindow rendering so offscreen
/// QPA ticks too. External linkage avoids -Wsubobject-linkage on Private.
class SteadyClock : public PhosphorAnimation::IMotionClock
{
public:
    std::chrono::nanoseconds now() const override
    {
        return std::chrono::steady_clock::now().time_since_epoch();
    }

    qreal refreshRate() const override
    {
        return kRefreshRateHz;
    }

    void requestFrame() override
    {
    }
};
} // namespace internal

namespace detail {

struct ShaderAttachResult
{
    PhosphorRendering::ShaderEffect* shaderItem = nullptr;
    QQuickItem* shaderSource = nullptr;
    QQuickItem* shaderAnchor = nullptr;
    bool foundExplicitAnchor = false;
    QList<QPointer<QQuickItem>> hiddenSiblings;
    std::shared_ptr<PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind> fboExtentKindPtr;
};

QQuickItem* findShaderAnchorRecursive(QQuickItem* root);

QList<QPointer<QQuickItem>> hideAnchorSiblings(QQuickItem* shaderAnchor, QQuickItem* shaderItem,
                                               QQuickItem* shaderSource, bool foundExplicitAnchor);

void syncShaderGeometryNow(QQuickItem* anchor, PhosphorRendering::ShaderEffect* shaderItem, QQuickItem* shaderSource,
                           PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind extent);

QQuickItem* createCaptureSource(QQuickItem* anchor, QQuickItem* parent, qreal offscreenCoord);
QObject* createHoverTracker(QQuickItem* anchor, PhosphorRendering::ShaderEffect* shaderItem);
void setCaptureActive(QQuickItem* capture, bool active);
void setCaptureSourceItem(QQuickItem* capture, QQuickItem* sourceItem);
bool isCaptureSource(const QQuickItem* item);
QPointF hoverTrackerPosition(const QQuickItem* shaderItem);

ShaderAttachResult attachShaderToAnchor(QQuickItem* target,
                                        const PhosphorAnimationShaders::AnimationShaderEffect& effect,
                                        const QString& shaderEffectId, const QVariantMap& shaderParameters,
                                        bool isShowLeg, const QStringList& shaderIncludePaths);

} // namespace detail

class SurfaceAnimator::Private
{
public:
    static constexpr std::uint32_t kInvalidTrackSlot = std::numeric_limits<std::uint32_t>::max();
    static constexpr std::uint32_t kTrackSlotsPerPage = 16;

    /// Composite key for in-flight tracks. A single Surface can host multiple
    /// independently animated targets simultaneously.
    struct TrackKey
    {
        PhosphorLayer::Surface* surface = nullptr;
        QQuickItem* target = nullptr;
        bool operator==(const TrackKey&) const = default;
    };

    /// Movable shader pieces extracted when retiring a track before teardown.
    struct TrackShaderState
    {
        QPointer<QQuickItem> target;
        QPointer<QQuickItem> shaderAnchor;
        bool foundExplicitAnchor = false;
        QPointer<PhosphorRendering::ShaderEffect> shaderItem;
        QPointer<QQuickItem> shaderSource;
        QList<QPointer<QQuickItem>> hiddenSiblings;
        QString shaderEffectId;
        std::shared_ptr<PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind> fboExtentKindPtr;
    };

    /// Per-(surface, target) in-flight slot stored inline in a paged pool.
    /// Stable slot addresses keep AnimatedValue instances valid across
    /// re-entrant track creation without heap-allocating each leg.
    struct TrackSlot
    {
        TrackKey key;
        QPointer<QQuickItem> target;
        QPointer<QQuickItem> shaderAnchor;
        bool foundExplicitAnchor = false;
        std::optional<PhosphorAnimation::AnimatedValue<qreal>> opacity;
        std::optional<PhosphorAnimation::AnimatedValue<qreal>> scale;
        std::optional<PhosphorAnimation::AnimatedValue<qreal>> shaderTime;
        QPointer<PhosphorRendering::ShaderEffect> shaderItem;
        QPointer<QQuickItem> shaderSource;
        QList<QPointer<QQuickItem>> hiddenSiblings;
        QString shaderEffectId;
        std::shared_ptr<PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind> fboExtentKindPtr;
        int pendingLegs = 0;
        bool shaderExclusive = false;
        qreal targetOpacity = 1.0;
        quint64 generation = 0;
        ISurfaceAnimator::CompletionCallback onComplete;
        int shaderFrameCount = 0;
        std::uint32_t activePos = kInvalidTrackSlot;
        bool alive = false;
    };

    struct TrackPage
    {
        std::array<TrackSlot, kTrackSlotsPerPage> slots;
    };

    struct TickRef
    {
        std::uint32_t slotIdx = kInvalidTrackSlot;
        quint64 generation = 0;
    };

    struct PendingReuseShader
    {
        QPointer<PhosphorRendering::ShaderEffect> shaderItem;
        QPointer<QQuickItem> shaderSource;
        QPointer<QQuickItem> shaderAnchor;
        bool foundExplicitAnchor = false;
        QString shaderEffectId;
        QPointer<QQuickItem> target;
        std::shared_ptr<PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind> fboExtentKindPtr;
    };

    struct PendingReuseEntry
    {
        TrackKey key;
        PendingReuseShader pending;
    };

    struct RoleConfigEntry
    {
        QString prefix;
        Config config;
    };

    Private(PhosphorAnimation::PhosphorProfileRegistry& registry,
            PhosphorAnimationShaders::AnimationShaderRegistry* shaderRegistry, Config defaults);

    TrackSlot& trackSlotAt(std::uint32_t slotIdx)
    {
        return m_trackPages[slotIdx / kTrackSlotsPerPage]->slots[slotIdx % kTrackSlotsPerPage];
    }

    const TrackSlot& trackSlotAt(std::uint32_t slotIdx) const
    {
        return m_trackPages[slotIdx / kTrackSlotsPerPage]->slots[slotIdx % kTrackSlotsPerPage];
    }

    std::uint32_t findTrackSlot(const TrackKey& key) const;
    std::uint32_t acquireTrackSlot(const TrackKey& key, quint64 generation);
    TrackShaderState extractShaderState(TrackSlot& slot);
    void retireTrackSlot(std::uint32_t slotIdx, bool cancelAnimatedValues);
    void drainPendingRetireSlots();

    PendingReuseEntry* findPendingReuse(const TrackKey& key);

    void teardownShaderLeg(PhosphorLayer::Surface* surface, TrackShaderState& state);
    void destroyPendingReuseEntry(PendingReuseShader& pending);
    void destroyPendingReuseFor(PhosphorLayer::Surface* surface);
    void destroyPendingReuseForKey(const TrackKey& key);
    void connectSurfaceCleanup(PhosphorLayer::Surface* surface);
    void cancelTrackingFor(PhosphorLayer::Surface* surface, QQuickItem* target);
    void cancelAllForSurface(PhosphorLayer::Surface* surface);
    const Config& configFor(const PhosphorLayer::Role& role) const;
    void runLeg(PhosphorLayer::Surface* surface, QQuickItem* target, qreal fromOpacity, qreal toOpacity,
                const QString& opacityProfilePath, qreal fromScale, qreal toScale, const QString& scaleProfilePath,
                const QString& shaderEffectId, const QString& shaderProfilePath, const QVariantMap& shaderParameters,
                ISurfaceAnimator::CompletionCallback onComplete);
    void legCompleted(PhosphorLayer::Surface* surface, QQuickItem* target, quint64 expectedGeneration = 0);
    void tickAll();
    void pushDynamicShaderUniforms(TrackSlot& track, qreal deltaSecs);
    void seedShaderUniformsAtAttach(TrackSlot& track);
    void ensureDriving();

    PhosphorAnimation::PhosphorProfileRegistry& m_registry;
    PhosphorAnimationShaders::AnimationShaderRegistry* m_shaderRegistry = nullptr;
    Config m_defaultConfig;
    bool m_enabled = true;
    QVector<float> m_audioSpectrum;
    qint64 m_lastShaderTickNs = 0;
    std::vector<RoleConfigEntry> m_configByRole;
    /// Shared clock declared before m_trackPages so AnimatedValue slots destruct
    /// before the clock disappears.
    internal::SteadyClock m_clock;
    /// Paged generational track pool with parallel active key/slot vectors.
    std::vector<std::unique_ptr<TrackPage>> m_trackPages;
    std::vector<std::uint32_t> m_freeTrackSlots;
    std::vector<TrackKey> m_activeTrackKeys;
    std::vector<std::uint32_t> m_activeTrackSlots;
    std::vector<std::uint32_t> m_pendingRetireSlots;
    std::vector<TickRef> m_tickScratch;
    int m_inAdvanceDepth = 0;
    /// Flat per-(surface, target) stash for dormant reusable shader pieces.
    std::vector<PendingReuseEntry> m_pendingReuse;
    QHash<PhosphorLayer::Surface*, QMetaObject::Connection> m_destroyedConnections;
    quint64 m_nextTrackGeneration = 1;
    /// Declared last so the timer stops and surface-destroyed lambdas disconnect
    /// before m_pendingReuse and m_trackPages tear down.
    QTimer m_driverTimer;
};

} // namespace PhosphorAnimationLayer
