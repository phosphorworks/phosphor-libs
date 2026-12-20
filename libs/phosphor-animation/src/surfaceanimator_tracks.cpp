// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "surfaceanimator_p.h"

#include <PhosphorAnimation/AnimationShaderContract.h>
#include <PhosphorAnimation/AnimationShaderItemConfig.h>
#include <PhosphorAnimation/AnimationShaderRegistry.h>
#include <PhosphorAnimation/MotionSpec.h>
#include <PhosphorAnimation/PhosphorProfileRegistry.h>
#include <PhosphorAnimation/Profile.h>
#include <PhosphorLayer/Surface.h>
#include <PhosphorRendering/ShaderEffect.h>

#include <QQuickItem>
#include <QVarLengthArray>

#include <functional>
#include <memory>

namespace PhosphorAnimationLayer {

using namespace detail;

namespace {

PhosphorAnimation::Profile resolveProfile(PhosphorAnimation::PhosphorProfileRegistry& registry, const QString& path)
{
    if (path.isEmpty()) {
        return PhosphorAnimation::Profile{}.withDefaults();
    }
    return registry.resolveWithInheritance(path);
}

PhosphorAnimation::MotionSpec<qreal> buildSpec(const PhosphorAnimation::Profile& profile,
                                               PhosphorAnimation::IMotionClock* clock,
                                               std::function<void(const qreal&)> onValueChanged,
                                               std::function<void()> onComplete)
{
    PhosphorAnimation::MotionSpec<qreal> spec;
    spec.profile = profile;
    spec.clock = clock;
    spec.onValueChanged = std::move(onValueChanged);
    spec.onComplete = std::move(onComplete);
    return spec;
}

} // namespace

// ══════════════════════════════════════════════════════════════════════════
// Paged track slot pool and flat reuse stash helpers
// ══════════════════════════════════════════════════════════════════════════

std::uint32_t SurfaceAnimator::Private::findTrackSlot(const TrackKey& key) const
{
    const std::size_t count = m_activeTrackKeys.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (m_activeTrackKeys[i] == key) {
            return m_activeTrackSlots[i];
        }
    }
    return kInvalidTrackSlot;
}

std::uint32_t SurfaceAnimator::Private::acquireTrackSlot(const TrackKey& key, quint64 generation)
{
    if (m_freeTrackSlots.empty()) {
        const std::uint32_t base = static_cast<std::uint32_t>(m_trackPages.size() * kTrackSlotsPerPage);
        m_trackPages.push_back(std::make_unique<TrackPage>());
        m_freeTrackSlots.reserve(m_freeTrackSlots.size() + kTrackSlotsPerPage);
        for (std::uint32_t i = kTrackSlotsPerPage; i > 0; --i) {
            m_freeTrackSlots.push_back(base + i - 1);
        }
    }
    const std::uint32_t slotIdx = m_freeTrackSlots.back();
    m_freeTrackSlots.pop_back();

    TrackSlot& slot = trackSlotAt(slotIdx);
    slot.key = key;
    slot.target = key.target;
    slot.shaderAnchor.clear();
    slot.foundExplicitAnchor = false;
    slot.opacity.reset();
    slot.scale.reset();
    slot.shaderTime.reset();
    slot.shaderItem = nullptr;
    slot.shaderSource = nullptr;
    slot.hiddenSiblings.clear();
    slot.shaderEffectId.clear();
    slot.fboExtentKindPtr.reset();
    slot.pendingLegs = 0;
    slot.shaderExclusive = false;
    slot.targetOpacity = 1.0;
    slot.generation = generation;
    slot.onComplete = {};
    slot.shaderFrameCount = 0;
    slot.activePos = static_cast<std::uint32_t>(m_activeTrackSlots.size());
    slot.alive = true;

    m_activeTrackKeys.push_back(key);
    m_activeTrackSlots.push_back(slotIdx);
    return slotIdx;
}

SurfaceAnimator::Private::TrackShaderState SurfaceAnimator::Private::extractShaderState(TrackSlot& slot)
{
    TrackShaderState state;
    state.target = slot.target;
    state.shaderAnchor = slot.shaderAnchor;
    state.foundExplicitAnchor = slot.foundExplicitAnchor;
    state.shaderItem = std::move(slot.shaderItem);
    state.shaderSource = std::move(slot.shaderSource);
    state.hiddenSiblings = std::move(slot.hiddenSiblings);
    state.shaderEffectId = std::move(slot.shaderEffectId);
    state.fboExtentKindPtr = std::move(slot.fboExtentKindPtr);

    slot.target.clear();
    slot.shaderAnchor.clear();
    slot.foundExplicitAnchor = false;
    slot.shaderItem = nullptr;
    slot.shaderSource = nullptr;
    slot.hiddenSiblings.clear();
    slot.shaderEffectId.clear();
    slot.fboExtentKindPtr.reset();
    return state;
}

void SurfaceAnimator::Private::retireTrackSlot(std::uint32_t slotIdx, bool cancelAnimatedValues)
{
    TrackSlot& slot = trackSlotAt(slotIdx);
    if (!slot.alive) {
        return;
    }

    const std::uint32_t pos = slot.activePos;
    const std::uint32_t lastSlotIdx = m_activeTrackSlots.back();
    m_activeTrackKeys[pos] = m_activeTrackKeys.back();
    m_activeTrackSlots[pos] = lastSlotIdx;
    trackSlotAt(lastSlotIdx).activePos = pos;
    m_activeTrackKeys.pop_back();
    m_activeTrackSlots.pop_back();

    slot.alive = false;
    slot.activePos = kInvalidTrackSlot;
    slot.onComplete = {};
    if (cancelAnimatedValues) {
        if (slot.opacity) {
            slot.opacity->cancel();
        }
        if (slot.scale) {
            slot.scale->cancel();
        }
        if (slot.shaderTime) {
            slot.shaderTime->cancel();
        }
    }

    if (m_inAdvanceDepth > 0) {
        // Defer destroying inline AnimatedValue members until tickAll unwinds.
        m_pendingRetireSlots.push_back(slotIdx);
    } else {
        slot.opacity.reset();
        slot.scale.reset();
        slot.shaderTime.reset();
        m_freeTrackSlots.push_back(slotIdx);
    }
}

void SurfaceAnimator::Private::drainPendingRetireSlots()
{
    if (m_pendingRetireSlots.empty()) {
        return;
    }
    for (const std::uint32_t slotIdx : m_pendingRetireSlots) {
        TrackSlot& slot = trackSlotAt(slotIdx);
        slot.opacity.reset();
        slot.scale.reset();
        slot.shaderTime.reset();
        m_freeTrackSlots.push_back(slotIdx);
    }
    m_pendingRetireSlots.clear();
}

SurfaceAnimator::Private::PendingReuseEntry* SurfaceAnimator::Private::findPendingReuse(const TrackKey& key)
{
    for (PendingReuseEntry& entry : m_pendingReuse) {
        if (entry.key == key) {
            return &entry;
        }
    }
    return nullptr;
}

// ══════════════════════════════════════════════════════════════════════════
// Shader teardown and reuse management
// ══════════════════════════════════════════════════════════════════════════

void SurfaceAnimator::Private::teardownShaderLeg(PhosphorLayer::Surface* surface, TrackShaderState& state)
{
    // Make shader pieces dormant before restoring siblings so a re-entrant
    // visibleChanged handler skips them in hideAnchorSiblings.
    if (state.shaderItem) {
        state.shaderItem->setVisible(false);
    }
    if (state.shaderSource) {
        setCaptureActive(state.shaderSource.data(), false);
    }
    for (const QPointer<QQuickItem>& sibling : state.hiddenSiblings) {
        if (sibling) {
            sibling->setVisible(true);
        }
    }
    state.hiddenSiblings.clear();

    if (!state.shaderItem || state.shaderEffectId.isEmpty()) {
        state.shaderItem = nullptr;
        state.shaderSource = nullptr;
        state.shaderAnchor.clear();
        state.foundExplicitAnchor = false;
        state.shaderEffectId.clear();
        state.fboExtentKindPtr.reset();
        return;
    }

    if (!state.target) {
        PendingReuseShader transient;
        transient.shaderItem = std::move(state.shaderItem);
        transient.shaderSource = std::move(state.shaderSource);
        transient.shaderAnchor = state.shaderAnchor;
        destroyPendingReuseEntry(transient);
        state.shaderItem = nullptr;
        state.shaderSource = nullptr;
        state.shaderAnchor.clear();
        state.foundExplicitAnchor = false;
        state.shaderEffectId.clear();
        state.fboExtentKindPtr.reset();
        return;
    }

    connectSurfaceCleanup(surface);
    const TrackKey key{surface, state.target.data()};
    PendingReuseEntry* existing = findPendingReuse(key);
    PendingReuseShader* pendingPtr = nullptr;
    if (existing) {
        if (existing->pending.shaderItem) {
            destroyPendingReuseEntry(existing->pending);
        }
        pendingPtr = &existing->pending;
    } else {
        m_pendingReuse.push_back(PendingReuseEntry{key, PendingReuseShader{}});
        pendingPtr = &m_pendingReuse.back().pending;
    }

    PendingReuseShader& pending = *pendingPtr;
    pending.shaderItem = std::move(state.shaderItem);
    pending.shaderSource = std::move(state.shaderSource);
    pending.shaderAnchor = state.shaderAnchor;
    pending.foundExplicitAnchor = state.foundExplicitAnchor;
    pending.shaderEffectId = std::move(state.shaderEffectId);
    pending.target = state.target;
    pending.fboExtentKindPtr = std::move(state.fboExtentKindPtr);

    if (pending.shaderItem) {
        pending.shaderItem->setVisible(false);
    }
    if (pending.shaderSource) {
        setCaptureActive(pending.shaderSource.data(), false);
    }

    state.shaderItem = nullptr;
    state.shaderSource = nullptr;
    state.shaderAnchor.clear();
    state.foundExplicitAnchor = false;
    state.shaderEffectId.clear();
    state.fboExtentKindPtr.reset();
}

void SurfaceAnimator::Private::destroyPendingReuseEntry(PendingReuseShader& pending)
{
    if (pending.shaderItem) {
        pending.shaderItem->setVisible(false);
    }
    if (pending.shaderSource) {
        setCaptureActive(pending.shaderSource.data(), false);
    }
    if (pending.shaderItem) {
        if (pending.shaderAnchor) {
            QObject::disconnect(pending.shaderAnchor.data(), nullptr, pending.shaderItem.data(), nullptr);
        }
        pending.shaderItem->deleteLater();
        pending.shaderItem = nullptr;
    }
    if (pending.shaderSource) {
        pending.shaderSource->deleteLater();
        pending.shaderSource = nullptr;
    }
    pending.shaderAnchor.clear();
    pending.foundExplicitAnchor = false;
    pending.shaderEffectId.clear();
    pending.target.clear();
    pending.fboExtentKindPtr.reset();
}

void SurfaceAnimator::Private::destroyPendingReuseFor(PhosphorLayer::Surface* surface)
{
    for (std::size_t i = 0; i < m_pendingReuse.size();) {
        if (m_pendingReuse[i].key.surface == surface) {
            destroyPendingReuseEntry(m_pendingReuse[i].pending);
            m_pendingReuse[i] = std::move(m_pendingReuse.back());
            m_pendingReuse.pop_back();
        } else {
            ++i;
        }
    }
}

void SurfaceAnimator::Private::destroyPendingReuseForKey(const TrackKey& key)
{
    for (std::size_t i = 0; i < m_pendingReuse.size(); ++i) {
        if (m_pendingReuse[i].key == key) {
            destroyPendingReuseEntry(m_pendingReuse[i].pending);
            m_pendingReuse[i] = std::move(m_pendingReuse.back());
            m_pendingReuse.pop_back();
            return;
        }
    }
}

void SurfaceAnimator::Private::connectSurfaceCleanup(PhosphorLayer::Surface* surface)
{
    if (m_destroyedConnections.contains(surface)) {
        return;
    }
    // The slot takes the pointer from the capture, not from the argument of the signal.
    // destroyed() fires from ~QObject, when the object is no longer a Surface, and a downcast of
    // that argument is undefined behavior even if the result is only compared. `surf` is a key
    // here and is never dereferenced.
    QMetaObject::Connection conn =
        QObject::connect(surface, &QObject::destroyed, &m_driverTimer, [this, surf = surface]() {
            destroyPendingReuseFor(surf);
            // Collect matching slot indices before retiring so swap-and-pop
            // does not skip active entries.
            QVarLengthArray<std::uint32_t, 8> matchingSlots;
            for (std::size_t i = 0; i < m_activeTrackKeys.size(); ++i) {
                if (m_activeTrackKeys[i].surface == surf) {
                    matchingSlots.append(m_activeTrackSlots[i]);
                }
            }
            for (const std::uint32_t slotIdx : matchingSlots) {
                TrackSlot& slot = trackSlotAt(slotIdx);
                if (!slot.alive) {
                    continue;
                }
                // Drop shader refs without touching dying surface items.
                slot.shaderItem = nullptr;
                slot.shaderSource = nullptr;
                slot.shaderAnchor.clear();
                slot.hiddenSiblings.clear();
                slot.shaderEffectId.clear();
                slot.fboExtentKindPtr.reset();
                retireTrackSlot(slotIdx, /*cancelAnimatedValues=*/true);
            }
            m_destroyedConnections.remove(surf);
        });
    m_destroyedConnections.insert(surface, conn);
}

void SurfaceAnimator::Private::cancelTrackingFor(PhosphorLayer::Surface* surface, QQuickItem* target)
{
    const std::uint32_t slotIdx = findTrackSlot(TrackKey{surface, target});
    if (slotIdx == kInvalidTrackSlot) {
        return;
    }
    TrackShaderState shaderState = extractShaderState(trackSlotAt(slotIdx));
    retireTrackSlot(slotIdx, /*cancelAnimatedValues=*/true);
    teardownShaderLeg(surface, shaderState);
}

void SurfaceAnimator::Private::cancelAllForSurface(PhosphorLayer::Surface* surface)
{
    QVarLengthArray<QQuickItem*, 16> targets;
    for (const TrackKey& key : m_activeTrackKeys) {
        if (key.surface == surface) {
            targets.append(key.target);
        }
    }
    for (QQuickItem* target : targets) {
        cancelTrackingFor(surface, target);
    }
}

void SurfaceAnimator::Private::runLeg(PhosphorLayer::Surface* surface, QQuickItem* target, qreal fromOpacity,
                                      qreal toOpacity, const QString& opacityProfilePath, qreal fromScale,
                                      qreal toScale, const QString& scaleProfilePath, const QString& shaderEffectId,
                                      const QString& shaderProfilePath, const QVariantMap& shaderParameters,
                                      ISurfaceAnimator::CompletionCallback onComplete)
{
    PhosphorAnimationShaders::AnimationShaderEffect resolvedShaderEff;
    QStringList animIncludePaths;
    if (!shaderEffectId.isEmpty() && m_shaderRegistry) {
        resolvedShaderEff = m_shaderRegistry->effect(shaderEffectId);
        if (PhosphorAnimationShaders::shaderEffectIsCompositorOnly(resolvedShaderEff)) {
            qCDebug(lcSurfaceAnimator) << "runLeg: shader effect" << shaderEffectId << "is compositor-only (appliesTo"
                                       << resolvedShaderEff.appliesTo << ") — skipping shader leg on daemon surface";
            resolvedShaderEff = {};
        }
        if (resolvedShaderEff.isValid()) {
            animIncludePaths = m_shaderRegistry->sharedIncludePaths();
            if (resolvedShaderEff.vertexShaderPath.isEmpty()) {
                resolvedShaderEff.vertexShaderPath = m_shaderRegistry->defaultVertexShaderPath();
            }
        }
    }

    const bool invisibleHide = !(toOpacity > fromOpacity) && fromOpacity <= 0.0;
    const bool keepShaderStash = resolvedShaderEff.isValid() && invisibleHide;
    const bool hasShaderLeg = resolvedShaderEff.isValid() && !invisibleHide;

    if (!target) {
        cancelAllForSurface(surface);
        qCWarning(lcSurfaceAnimator) << "runLeg called with null target — onComplete fires synchronously";
        if (onComplete) {
            onComplete();
        }
        return;
    }

    cancelTrackingFor(surface, target);
    // If cancelTrackingFor's sibling restore re-entered beginShow/beginHide for
    // this same target, the newer nested leg wins.
    if (findTrackSlot(TrackKey{surface, target}) != kInvalidTrackSlot) {
        return;
    }

    QPointer<PhosphorRendering::ShaderEffect> reusedShaderItem;
    QPointer<QQuickItem> reusedShaderSource;
    QPointer<QQuickItem> reusedShaderAnchor;
    bool reusedFoundExplicit = false;
    std::shared_ptr<PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind> reusedFboExtentKindPtr;
    if (hasShaderLeg) {
        const TrackKey key{surface, target};
        for (std::size_t i = 0; i < m_pendingReuse.size(); ++i) {
            if (m_pendingReuse[i].key != key) {
                continue;
            }
            PendingReuseShader& pending = m_pendingReuse[i].pending;
            QQuickItem* currentAnchor = findShaderAnchorRecursive(target);
            const bool anchorMatches = pending.foundExplicitAnchor
                ? (currentAnchor != nullptr && currentAnchor == pending.shaderAnchor.data())
                : (currentAnchor == nullptr && pending.shaderAnchor.data() == target);
            if (pending.shaderItem && pending.shaderAnchor && pending.shaderEffectId == shaderEffectId
                && pending.target.data() == target && anchorMatches) {
                reusedShaderItem = std::move(pending.shaderItem);
                reusedShaderSource = std::move(pending.shaderSource);
                reusedShaderAnchor = pending.shaderAnchor;
                reusedFoundExplicit = pending.foundExplicitAnchor;
                reusedFboExtentKindPtr = std::move(pending.fboExtentKindPtr);
                if (reusedFboExtentKindPtr) {
                    *reusedFboExtentKindPtr = resolvedShaderEff.fboExtentKind;
                }
            } else {
                destroyPendingReuseEntry(pending);
            }
            m_pendingReuse[i] = std::move(m_pendingReuse.back());
            m_pendingReuse.pop_back();
            break;
        }
    } else if (!keepShaderStash) {
        destroyPendingReuseForKey(TrackKey{surface, target});
    }

    PhosphorAnimation::IMotionClock* clock = &m_clock;

    const bool hasScaleLeg = !scaleProfilePath.isEmpty() && !hasShaderLeg && !invisibleHide;
    const int legCount = 1 + (hasScaleLeg ? 1 : 0) + (hasShaderLeg ? 1 : 0);

    const quint64 legGeneration = m_nextTrackGeneration++;
    connectSurfaceCleanup(surface);
    const std::uint32_t slotIdx = acquireTrackSlot(TrackKey{surface, target}, legGeneration);
    {
        TrackSlot& slot = trackSlotAt(slotIdx);
        slot.onComplete = std::move(onComplete);
        slot.pendingLegs = legCount;
        slot.shaderExclusive = hasShaderLeg;
        slot.targetOpacity = toOpacity;
    }

    const bool isShowLeg = (toOpacity > fromOpacity);
    if (hasShaderLeg) {
        target->setOpacity(isShowLeg ? toOpacity : fromOpacity);
        target->setScale(1.0);
    } else {
        target->setOpacity(fromOpacity);
        if (!hasScaleLeg && isShowLeg) {
            target->setScale(1.0);
        }
    }
    if (hasScaleLeg) {
        target->setScale(fromScale);
    }

    {
        TrackSlot& slot = trackSlotAt(slotIdx);
        if (!slot.alive || slot.generation != legGeneration) {
            if (reusedShaderItem || reusedShaderSource) {
                PendingReuseShader transient;
                transient.shaderItem = reusedShaderItem;
                transient.shaderSource = reusedShaderSource;
                transient.shaderAnchor = reusedShaderAnchor;
                destroyPendingReuseEntry(transient);
            }
            return;
        }
        if (!hasShaderLeg) {
            slot.opacity.emplace();
        }
        if (hasScaleLeg) {
            slot.scale.emplace();
        }
        if (hasShaderLeg) {
            QPointer<PhosphorRendering::ShaderEffect> newShaderItem;
            QPointer<QQuickItem> newShaderSource;
            QPointer<QQuickItem> newShaderAnchor;
            bool newFoundExplicit = false;
            QList<QPointer<QQuickItem>> newHidden;
            std::shared_ptr<PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind> newFboExtentKindPtr;
            if (reusedShaderItem) {
                if (reusedShaderSource) {
                    setCaptureSourceItem(reusedShaderSource.data(), nullptr);
                    setCaptureActive(reusedShaderSource.data(), true);
                    setCaptureSourceItem(reusedShaderSource.data(), reusedShaderAnchor.data());
                }
                reusedShaderItem->setVisible(true);
                applyEffectStaticConfig(reusedShaderItem.data(), resolvedShaderEff, animIncludePaths);
                syncShaderGeometryNow(reusedShaderAnchor.data(), reusedShaderItem.data(), reusedShaderSource.data(),
                                      reusedFboExtentKindPtr
                                          ? *reusedFboExtentKindPtr
                                          : PhosphorAnimationShaders::AnimationShaderEffect::FboExtentKind::Anchor);
                reusedShaderItem->setITime(isShowLeg ? qreal(0.0) : qreal(1.0));
                reusedShaderItem->setIsReversed(!isShowLeg);
                reusedShaderItem->setLegSeed(PhosphorAnimationShaders::AnimationShaderContract::drawLegSeed());
                const QVariantMap translated =
                    PhosphorAnimationShaders::AnimationShaderRegistry::translateAnimationParams(resolvedShaderEff,
                                                                                                shaderParameters);
                if (!translated.isEmpty()) {
                    reusedShaderItem->setShaderParams(translated);
                }
                newHidden = hideAnchorSiblings(reusedShaderAnchor.data(), reusedShaderItem.data(),
                                               reusedShaderSource.data(), reusedFoundExplicit);
                newShaderItem = reusedShaderItem;
                newShaderSource = reusedShaderSource;
                newShaderAnchor = reusedShaderAnchor;
                newFoundExplicit = reusedFoundExplicit;
                newFboExtentKindPtr = std::move(reusedFboExtentKindPtr);
            } else {
                ShaderAttachResult attached = attachShaderToAnchor(target, resolvedShaderEff, shaderEffectId,
                                                                   shaderParameters, isShowLeg, animIncludePaths);
                newShaderItem = attached.shaderItem;
                newShaderSource = attached.shaderSource;
                newShaderAnchor = attached.shaderAnchor;
                newFoundExplicit = attached.foundExplicitAnchor;
                newHidden = std::move(attached.hiddenSiblings);
                newFboExtentKindPtr = std::move(attached.fboExtentKindPtr);
            }

            TrackSlot& checkSlot = trackSlotAt(slotIdx);
            if (!checkSlot.alive || checkSlot.generation != legGeneration) {
                const std::uint32_t replacementIdx = findTrackSlot(TrackKey{surface, target});
                if (replacementIdx != kInvalidTrackSlot && trackSlotAt(replacementIdx).shaderItem) {
                    TrackSlot& replacement = trackSlotAt(replacementIdx);
                    for (const QPointer<QQuickItem>& sibling : newHidden) {
                        QQuickItem* raw = sibling.data();
                        if (!raw) {
                            continue;
                        }
                        if (raw == static_cast<QQuickItem*>(replacement.shaderItem.data())) {
                            raw->setVisible(true);
                        } else if (raw != static_cast<QQuickItem*>(replacement.shaderSource.data())) {
                            replacement.hiddenSiblings.append(sibling);
                        }
                    }
                } else {
                    for (const QPointer<QQuickItem>& sibling : newHidden) {
                        if (sibling) {
                            sibling->setVisible(true);
                        }
                    }
                }
                PendingReuseShader transient;
                transient.shaderItem = newShaderItem;
                transient.shaderSource = newShaderSource;
                transient.shaderAnchor = newShaderAnchor;
                destroyPendingReuseEntry(transient);
                return;
            }
            checkSlot.shaderItem = newShaderItem;
            checkSlot.shaderSource = newShaderSource;
            checkSlot.shaderAnchor = newShaderAnchor;
            checkSlot.foundExplicitAnchor = newFoundExplicit;
            checkSlot.hiddenSiblings = std::move(newHidden);
            checkSlot.shaderEffectId = shaderEffectId;
            checkSlot.fboExtentKindPtr = std::move(newFboExtentKindPtr);
            checkSlot.shaderTime.emplace();
            seedShaderUniformsAtAttach(checkSlot);
        }
    }

    if (hasShaderLeg) {
        const TrackSlot& checkSlot = trackSlotAt(slotIdx);
        if (!checkSlot.alive || checkSlot.generation != legGeneration) {
            return;
        }
        legCompleted(surface, target, legGeneration);
    } else {
        TrackSlot& slot = trackSlotAt(slotIdx);
        if (!slot.alive || slot.generation != legGeneration) {
            return;
        }
        if (!slot.opacity) {
            legCompleted(surface, target, legGeneration);
            return;
        }
        const bool opacityStarted =
            slot.opacity->start(fromOpacity, toOpacity,
                                buildSpec(
                                    resolveProfile(m_registry, opacityProfilePath), clock,
                                    [this, slotIdx, legGeneration](const qreal& v) {
                                        const TrackSlot& s = trackSlotAt(slotIdx);
                                        if (!s.alive || s.generation != legGeneration || !s.target) {
                                            return;
                                        }
                                        s.target->setOpacity(qBound(qreal(0.0), v, qreal(1.0)));
                                    },
                                    [this, surface, target, legGeneration]() {
                                        legCompleted(surface, target, legGeneration);
                                    }));
        if (!opacityStarted) {
            legCompleted(surface, target, legGeneration);
        }
    }

    if (hasScaleLeg) {
        TrackSlot& slot = trackSlotAt(slotIdx);
        if (!slot.alive || slot.generation != legGeneration) {
            return;
        }
        if (!slot.scale) {
            legCompleted(surface, target, legGeneration);
            return;
        }
        const bool scaleStarted =
            slot.scale->start(fromScale, toScale,
                              buildSpec(
                                  resolveProfile(m_registry, scaleProfilePath), clock,
                                  [this, slotIdx, legGeneration](const qreal& v) {
                                      const TrackSlot& s = trackSlotAt(slotIdx);
                                      if (!s.alive || s.generation != legGeneration || !s.target) {
                                          return;
                                      }
                                      s.target->setScale(qMax(qreal(0.0), v));
                                  },
                                  [this, surface, target, legGeneration]() {
                                      legCompleted(surface, target, legGeneration);
                                  }));
        if (!scaleStarted) {
            legCompleted(surface, target, legGeneration);
        }
    }

    if (hasShaderLeg) {
        TrackSlot& slot = trackSlotAt(slotIdx);
        if (!slot.alive || slot.generation != legGeneration) {
            return;
        }
        if (!slot.shaderTime || !slot.shaderItem) {
            legCompleted(surface, target, legGeneration);
            return;
        }
        const QString shaderLegProfilePath = shaderProfilePath.isEmpty() ? opacityProfilePath : shaderProfilePath;
        if (shaderLegProfilePath.isEmpty()) {
            qCDebug(lcSurfaceAnimator)
                << "shader leg falling back to library defaults (150ms OutCubic) — both shader and opacity "
                   "profile paths are empty for surface"
                << surface;
        }
        const qreal shaderFrom = isShowLeg ? qreal(0.0) : qreal(1.0);
        const qreal shaderTo = isShowLeg ? qreal(1.0) : qreal(0.0);
        const PhosphorAnimation::Profile shaderLegProfile = resolveProfile(m_registry, shaderLegProfilePath);
        qCDebug(lcSurfaceAnimator).nospace()
            << "shader leg start: path=" << shaderLegProfilePath << " duration=" << shaderLegProfile.effectiveDuration()
            << "ms surface=" << surface;
        const bool shaderStarted =
            slot.shaderTime->start(shaderFrom, shaderTo,
                                   buildSpec(
                                       shaderLegProfile, clock,
                                       [this, slotIdx, legGeneration](const qreal& v) {
                                           const TrackSlot& s = trackSlotAt(slotIdx);
                                           if (!s.alive || s.generation != legGeneration || !s.shaderItem) {
                                               return;
                                           }
                                           s.shaderItem->setITime(qBound(qreal(0.0), v, qreal(1.0)));
                                       },
                                       [this, surface, target, legGeneration]() {
                                           legCompleted(surface, target, legGeneration);
                                       }));
        if (!shaderStarted) {
            legCompleted(surface, target, legGeneration);
        }
    }

    if (!m_activeTrackSlots.empty()) {
        ensureDriving();
    }
}

void SurfaceAnimator::Private::legCompleted(PhosphorLayer::Surface* surface, QQuickItem* target,
                                            quint64 expectedGeneration)
{
    const std::uint32_t slotIdx = findTrackSlot(TrackKey{surface, target});
    if (slotIdx == kInvalidTrackSlot) {
        return;
    }
    TrackSlot& slot = trackSlotAt(slotIdx);
    if (expectedGeneration != 0 && slot.generation != expectedGeneration) {
        return;
    }
    --slot.pendingLegs;
    if (slot.pendingLegs > 0) {
        return;
    }

    const QPointer<QQuickItem> snapTarget = slot.shaderExclusive ? slot.target : QPointer<QQuickItem>();
    const qreal snapOpacity = slot.targetOpacity;
    auto onComplete = std::move(slot.onComplete);
    TrackShaderState shaderState = extractShaderState(slot);
    retireTrackSlot(slotIdx, /*cancelAnimatedValues=*/false);

    teardownShaderLeg(surface, shaderState);

    if (snapTarget && findTrackSlot(TrackKey{surface, snapTarget.data()}) == kInvalidTrackSlot) {
        snapTarget->setOpacity(snapOpacity);
    }
    if (onComplete) {
        onComplete();
    }
}

} // namespace PhosphorAnimationLayer
