// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "surfaceanimator_p.h"

#include <PhosphorLayer/Role.h>
#include <PhosphorLayer/Surface.h>
#include <PhosphorLayer/SurfaceConfig.h>
#include <PhosphorRendering/ShaderEffect.h>

#include <QQuickItem>

#include <chrono>
#include <cstddef>
#include <memory>

namespace PhosphorAnimationLayer {

Q_LOGGING_CATEGORY(lcSurfaceAnimator, "phosphoranimationlayer.surfaceanimator")

// ══════════════════════════════════════════════════════════════════════════
// SurfaceAnimator::Private
// ══════════════════════════════════════════════════════════════════════════

SurfaceAnimator::Private::Private(PhosphorAnimation::PhosphorProfileRegistry& registry,
                                  PhosphorAnimationShaders::AnimationShaderRegistry* shaderRegistry, Config defaults)
    : m_registry(registry)
    , m_shaderRegistry(shaderRegistry)
    , m_defaultConfig(std::move(defaults))
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
    static_assert(offsetof(Private, m_driverTimer) > offsetof(Private, m_pendingReuse),
                  "m_driverTimer must be declared AFTER m_pendingReuse so connectSurfaceCleanup's "
                  "destroyed-lambda is auto-disconnected before the stash it touches dies.");
    static_assert(offsetof(Private, m_driverTimer) > offsetof(Private, m_trackPages),
                  "m_driverTimer must be declared AFTER m_trackPages so connectSurfaceCleanup's "
                  "destroyed-lambda is auto-disconnected before the pool it touches dies.");
#pragma GCC diagnostic pop

    m_driverTimer.setInterval(std::chrono::milliseconds(kTickIntervalMs));
    m_driverTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&m_driverTimer, &QTimer::timeout, [this]() {
        tickAll();
    });
}

/// Look up the per-role config by longest prefix match on scopePrefix with a
/// '-' boundary, falling back to m_defaultConfig without copying Config.
const SurfaceAnimator::Config& SurfaceAnimator::Private::configFor(const PhosphorLayer::Role& role) const
{
    const QString& target = role.scopePrefix;
    qsizetype bestLen = -1;
    const Config* bestCfg = &m_defaultConfig;
    for (const RoleConfigEntry& entry : m_configByRole) {
        const QString& key = entry.prefix;
        if (key.isEmpty() || !target.startsWith(key)) {
            continue;
        }
        if (target.size() != key.size() && target.at(key.size()) != QLatin1Char('-')) {
            continue;
        }
        if (key.size() > bestLen) {
            bestLen = key.size();
            bestCfg = &entry.config;
        }
    }
    return *bestCfg;
}

// ══════════════════════════════════════════════════════════════════════════
// SurfaceAnimator
// ══════════════════════════════════════════════════════════════════════════

SurfaceAnimator::SurfaceAnimator(PhosphorAnimation::PhosphorProfileRegistry& registry, Config defaults)
    : SurfaceAnimator(registry, nullptr, std::move(defaults))
{
}

SurfaceAnimator::SurfaceAnimator(PhosphorAnimation::PhosphorProfileRegistry& registry,
                                 PhosphorAnimationShaders::AnimationShaderRegistry* shaderRegistry, Config defaults)
    : d(std::make_unique<Private>(registry, shaderRegistry, std::move(defaults)))
{
}

SurfaceAnimator::SurfaceAnimator(PhosphorAnimation::PhosphorProfileRegistry& registry)
    : SurfaceAnimator(registry, Config{})
{
}

SurfaceAnimator::~SurfaceAnimator()
{
    // Stop the timer first so no tick races with teardown.
    d->m_driverTimer.stop();

    // Extract active shader pieces and cancel in-flight animations before
    // restoring siblings or calling deleteLater.
    std::vector<Private::TrackShaderState> leftovers;
    leftovers.reserve(d->m_activeTrackSlots.size());
    const auto activeSlots = std::move(d->m_activeTrackSlots);
    d->m_activeTrackSlots.clear();
    d->m_activeTrackKeys.clear();

    for (const std::uint32_t slotIdx : activeSlots) {
        Private::TrackSlot& slot = d->trackSlotAt(slotIdx);
        slot.alive = false;
        slot.activePos = Private::kInvalidTrackSlot;
        slot.onComplete = {};
        if (slot.opacity) {
            slot.opacity->cancel();
        }
        if (slot.scale) {
            slot.scale->cancel();
        }
        if (slot.shaderTime) {
            slot.shaderTime->cancel();
        }
        leftovers.push_back(d->extractShaderState(slot));
        slot.opacity.reset();
        slot.scale.reset();
        slot.shaderTime.reset();
        d->m_freeTrackSlots.push_back(slotIdx);
    }

    for (Private::TrackShaderState& state : leftovers) {
        for (const QPointer<QQuickItem>& sibling : state.hiddenSiblings) {
            if (sibling) {
                sibling->setVisible(true);
            }
        }
        if (state.shaderItem) {
            Private::PendingReuseShader transient;
            transient.shaderItem = std::move(state.shaderItem);
            transient.shaderSource = std::move(state.shaderSource);
            transient.shaderAnchor = state.shaderAnchor;
            d->destroyPendingReuseEntry(transient);
        }
    }

    auto reuseLeftovers = std::move(d->m_pendingReuse);
    d->m_pendingReuse.clear();
    for (Private::PendingReuseEntry& entry : reuseLeftovers) {
        d->destroyPendingReuseEntry(entry.pending);
    }

    d->drainPendingRetireSlots();
}

void SurfaceAnimator::registerConfigForRole(const PhosphorLayer::Role& role, Config cfg)
{
    for (Private::RoleConfigEntry& entry : d->m_configByRole) {
        if (entry.prefix == role.scopePrefix) {
            entry.config = std::move(cfg);
            return;
        }
    }
    d->m_configByRole.push_back(Private::RoleConfigEntry{role.scopePrefix, std::move(cfg)});
}

SurfaceAnimator::Config SurfaceAnimator::configForRole(const PhosphorLayer::Role& role) const
{
    return d->configFor(role);
}

void SurfaceAnimator::setDefaultConfig(Config cfg)
{
    d->m_defaultConfig = std::move(cfg);
}

SurfaceAnimator::Config SurfaceAnimator::defaultConfig() const
{
    return d->m_defaultConfig;
}

void SurfaceAnimator::setAnimationShaderRegistry(PhosphorAnimationShaders::AnimationShaderRegistry* registry)
{
    d->m_shaderRegistry = registry;
}

void SurfaceAnimator::setAudioSpectrum(const QVector<float>& spectrum)
{
    d->m_audioSpectrum = spectrum;
    for (const std::uint32_t slotIdx : d->m_activeTrackSlots) {
        Private::TrackSlot& track = d->trackSlotAt(slotIdx);
        if (track.shaderItem) {
            track.shaderItem->setAudioSpectrum(spectrum);
        }
    }
}

void SurfaceAnimator::beginShow(PhosphorLayer::Surface* surface, QQuickItem* rootItem, CompletionCallback onComplete)
{
    if (!surface) {
        if (onComplete) {
            onComplete();
        }
        return;
    }
    if (!d->m_enabled) {
        if (!rootItem) {
            qCWarning(lcSurfaceAnimator)
                << "beginShow on null rootItem with gate off; surface visibility unchanged but onComplete will fire";
        }
        d->cancelTrackingFor(surface, rootItem);
        if (rootItem) {
            rootItem->setOpacity(1.0);
            rootItem->setScale(1.0);
        }
        if (onComplete) {
            onComplete();
        }
        return;
    }
    const Config cfg = d->configFor(surface->config().role);
    const qreal fromOpacity = 0.0;
    const qreal toScale = 1.0;
    qreal fromScale = 1.0;
    if (!cfg.showScaleProfile.isEmpty()) {
        const qreal liveScale = rootItem ? rootItem->scale() : 1.0;
        fromScale = (liveScale < toScale) ? liveScale : cfg.showScaleFrom;
    }

    d->runLeg(surface, rootItem, fromOpacity, /*toOpacity=*/1.0, cfg.showProfile, fromScale, toScale,
              cfg.showScaleProfile, cfg.showShaderEffectId, cfg.showShaderProfile, cfg.showShaderParameters,
              std::move(onComplete));
}

void SurfaceAnimator::beginHide(PhosphorLayer::Surface* surface, QQuickItem* rootItem, CompletionCallback onComplete)
{
    if (!surface) {
        if (onComplete) {
            onComplete();
        }
        return;
    }
    if (!d->m_enabled) {
        if (!rootItem) {
            qCWarning(lcSurfaceAnimator)
                << "beginHide on null rootItem with gate off; surface visibility unchanged but onComplete will fire";
        }
        d->cancelTrackingFor(surface, rootItem);
        if (rootItem) {
            rootItem->setOpacity(0.0);
            rootItem->setScale(1.0);
        }
        if (onComplete) {
            onComplete();
        }
        return;
    }
    const Config cfg = d->configFor(surface->config().role);
    const qreal fromOpacity = rootItem ? rootItem->opacity() : 1.0;
    const qreal fromScale = (cfg.hideScaleProfile.isEmpty() || !rootItem) ? 1.0 : rootItem->scale();
    const qreal toScale = cfg.hideScaleProfile.isEmpty() ? 1.0 : cfg.hideScaleTo;
    d->runLeg(surface, rootItem, fromOpacity, /*toOpacity=*/0.0, cfg.hideProfile, fromScale, toScale,
              cfg.hideScaleProfile, cfg.hideShaderEffectId, cfg.hideShaderProfile, cfg.hideShaderParameters,
              std::move(onComplete));
}

void SurfaceAnimator::cancel(PhosphorLayer::Surface* surface)
{
    if (!surface) {
        return;
    }
    d->cancelAllForSurface(surface);
}

void SurfaceAnimator::releaseParkedShaders()
{
    auto parked = std::move(d->m_pendingReuse);
    d->m_pendingReuse.clear();
    for (Private::PendingReuseEntry& entry : parked) {
        d->destroyPendingReuseEntry(entry.pending);
    }
}

bool SurfaceAnimator::hasParkedShaders() const
{
    return !d->m_pendingReuse.empty();
}

void SurfaceAnimator::beginShow(PhosphorLayer::Surface* surface, QQuickItem* rootItem,
                                const PhosphorLayer::Role& configRole, CompletionCallback onComplete)
{
    if (!surface) {
        if (onComplete) {
            onComplete();
        }
        return;
    }
    if (!d->m_enabled) {
        if (!rootItem) {
            qCWarning(lcSurfaceAnimator)
                << "beginShow on null rootItem with gate off; surface visibility unchanged but onComplete will fire";
        }
        d->cancelTrackingFor(surface, rootItem);
        if (rootItem) {
            rootItem->setOpacity(1.0);
            rootItem->setScale(1.0);
        }
        if (onComplete) {
            onComplete();
        }
        return;
    }
    const Config cfg = d->configFor(configRole);
    const qreal fromOpacity = 0.0;
    const qreal toScale = 1.0;
    qreal fromScale = 1.0;
    if (!cfg.showScaleProfile.isEmpty()) {
        const qreal liveScale = rootItem ? rootItem->scale() : 1.0;
        fromScale = (liveScale < toScale) ? liveScale : cfg.showScaleFrom;
    }
    d->runLeg(surface, rootItem, fromOpacity, /*toOpacity=*/1.0, cfg.showProfile, fromScale, toScale,
              cfg.showScaleProfile, cfg.showShaderEffectId, cfg.showShaderProfile, cfg.showShaderParameters,
              std::move(onComplete));
}

void SurfaceAnimator::beginHide(PhosphorLayer::Surface* surface, QQuickItem* rootItem,
                                const PhosphorLayer::Role& configRole, CompletionCallback onComplete)
{
    if (!surface) {
        if (onComplete) {
            onComplete();
        }
        return;
    }
    if (!d->m_enabled) {
        if (!rootItem) {
            qCWarning(lcSurfaceAnimator)
                << "beginHide on null rootItem with gate off; surface visibility unchanged but onComplete will fire";
        }
        d->cancelTrackingFor(surface, rootItem);
        if (rootItem) {
            rootItem->setOpacity(0.0);
            rootItem->setScale(1.0);
        }
        if (onComplete) {
            onComplete();
        }
        return;
    }
    const Config cfg = d->configFor(configRole);
    const qreal fromOpacity = rootItem ? rootItem->opacity() : 1.0;
    const qreal fromScale = (cfg.hideScaleProfile.isEmpty() || !rootItem) ? 1.0 : rootItem->scale();
    const qreal toScale = cfg.hideScaleProfile.isEmpty() ? 1.0 : cfg.hideScaleTo;
    d->runLeg(surface, rootItem, fromOpacity, /*toOpacity=*/0.0, cfg.hideProfile, fromScale, toScale,
              cfg.hideScaleProfile, cfg.hideShaderEffectId, cfg.hideShaderProfile, cfg.hideShaderParameters,
              std::move(onComplete));
}

void SurfaceAnimator::setEnabled(bool enabled)
{
    if (d->m_enabled == enabled) {
        return;
    }
    d->m_enabled = enabled;
}

bool SurfaceAnimator::isEnabled() const
{
    return d->m_enabled;
}

} // namespace PhosphorAnimationLayer
