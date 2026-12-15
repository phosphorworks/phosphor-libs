// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Virtual screen configuration, geometry, and lookup methods.
// Part of ScreenManager — split for SRP.

#include "PhosphorScreens/Manager.h"

#include "PhosphorScreens/VirtualScreen.h"
#include "screenslogging.h"
#include "virtualidview.h"

#include <PhosphorIdentity/VirtualScreenId.h>

#include <algorithm>
#include <limits>

namespace PhosphorScreens {

namespace {
/// Minimum usable dimension (pixels) for a virtual screen available area.
/// If panel intersection leaves less than this, fall back to full virtual
/// geometry.
constexpr int MinUsableScreenDimension = 100;

/// Squared edge distance from a point to a rectangle (0 if inside).
/// qint64 to avoid overflow when squaring large pixel distances.
/// Exclusive-right semantics match VirtualScreenDef::absoluteGeometry()
/// — avoids dist=0 ties at boundary pixels between adjacent VSs.
qint64 edgeDistance(const QRect& rect, const QPoint& point)
{
    const qint64 dx = qMax(
        qint64(0),
        qMax(qint64(rect.left()) - qint64(point.x()), qint64(point.x()) - (qint64(rect.x()) + qint64(rect.width()))));
    const qint64 dy = qMax(
        qint64(0),
        qMax(qint64(rect.top()) - qint64(point.y()), qint64(point.y()) - (qint64(rect.y()) + qint64(rect.height()))));
    return dx * dx + dy * dy;
}

/// Exclusive-right containment: a point at x+width or y+height belongs
/// to the next virtual screen, not this one.
inline bool containsExclusive(const QRect& r, const QPoint& p) noexcept
{
    return p.x() >= r.x() && p.x() < r.x() + r.width() && p.y() >= r.y() && p.y() < r.y() + r.height();
}

using Detail::isVirtualView;
using Detail::physicalIdView;

/// Hit-test a contiguous slice of precomputed virtual-screen rects.
/// Returns the flat index of the containing virtual screen, or the nearest
/// by squared edge distance when no rect contains @p globalPos.
int findVirtualScreenInSlice(const QRect* absGeoms, int offset, int count, const QPoint& globalPos) noexcept
{
    const int end = offset + count;
    for (int i = offset; i < end; ++i) {
        if (containsExclusive(absGeoms[i], globalPos)) {
            return i;
        }
    }
    int nearestIdx = -1;
    qint64 minDist = std::numeric_limits<qint64>::max();
    for (int i = offset; i < end; ++i) {
        const qint64 dist = edgeDistance(absGeoms[i], globalPos);
        if (dist < minDist) {
            minDist = dist;
            nearestIdx = i;
        }
    }
    return nearestIdx;
}
} // namespace

bool ScreenManager::setVirtualScreenConfig(const QString& physicalScreenId, const VirtualScreenConfig& config)
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    if (physicalScreenId.isEmpty()) {
        qCWarning(lcPhosphorScreens) << "setVirtualScreenConfig: empty physicalScreenId";
        return false;
    }

    if (config.isEmpty()) {
        if (!m_virtualConfigs.contains(physicalScreenId)) {
            return true;
        }
        m_virtualConfigs.remove(physicalScreenId);
        m_effectiveScreenIdsDirty = true;
        invalidateVirtualGeometryCache(physicalScreenId);
        Q_EMIT virtualScreensChanged(physicalScreenId);
        return true;
    }

    QString error;
    if (!VirtualScreenConfig::isValid(config, physicalScreenId, m_cfg.maxVirtualScreensPerPhysical, &error)) {
        qCWarning(lcPhosphorScreens) << "setVirtualScreenConfig: rejected invalid config —" << error;
        return false;
    }

    const VirtualScreenConfig oldConfig = m_virtualConfigs.value(physicalScreenId);
    // approxEqual (not operator==) so a JSON-roundtripped config that
    // picked up tiny float deltas on load compares equal to the in-memory
    // source we wrote. Exact operator== here would re-emit the change
    // chain every reload. This is a change-detection skip-gate; the
    // tolerance is never observed by downstream state.
    if (oldConfig.approxEqual(config)) {
        return true;
    }

    // Detect "regions-only" changes — same VS IDs, just different rects.
    bool regionsOnly = false;
    if (oldConfig.screens.size() == config.screens.size() && oldConfig.screens.size() >= 2) {
        regionsOnly = true;
        const int count = static_cast<int>(config.screens.size());
        auto matchesMetadata = [](const VirtualScreenDef& oldDef, const VirtualScreenDef& newDef) {
            // displayName deliberately participates in topology detection:
            // OSD labels and any downstream consumer that caches by
            // display name need the full virtualScreensChanged fan-out,
            // not the cheap regions-only one (see
            // testSignal_displayNameOnly_firesVirtualScreensChanged).
            return oldDef.displayName == newDef.displayName && oldDef.index == newDef.index
                && oldDef.physicalScreenId == newDef.physicalScreenId;
        };
        if (count <= 16) {
            for (int i = 0; i < count; ++i) {
                const VirtualScreenDef& newDef = config.screens[i];
                const VirtualScreenDef* oldDef = nullptr;
                if (oldConfig.screens[i].id == newDef.id) {
                    oldDef = &oldConfig.screens[i];
                } else {
                    for (int j = 0; j < count; ++j) {
                        if (oldConfig.screens[j].id == newDef.id) {
                            oldDef = &oldConfig.screens[j];
                            break;
                        }
                    }
                }
                if (!oldDef || !matchesMetadata(*oldDef, newDef)) {
                    regionsOnly = false;
                    break;
                }
            }
        } else {
            QHash<QString, const VirtualScreenDef*> oldById;
            oldById.reserve(count);
            for (const auto& def : oldConfig.screens) {
                oldById.insert(def.id, &def);
            }
            for (const auto& newDef : config.screens) {
                const auto it = oldById.constFind(newDef.id);
                if (it == oldById.constEnd() || !matchesMetadata(*it.value(), newDef)) {
                    regionsOnly = false;
                    break;
                }
            }
        }
    }

    m_virtualConfigs.insert(physicalScreenId, config);
    m_effectiveScreenIdsDirty = true;
    invalidateVirtualGeometryCache(physicalScreenId);
    if (regionsOnly) {
        Q_EMIT virtualScreenRegionsChanged(physicalScreenId);
    } else {
        Q_EMIT virtualScreensChanged(physicalScreenId);
    }
    return true;
}

VirtualScreenConfig ScreenManager::virtualScreenConfig(const QString& physicalScreenId) const
{
    return m_virtualConfigs.value(physicalScreenId);
}

void ScreenManager::refreshVirtualConfigs(const QHash<QString, VirtualScreenConfig>& configs)
{
    QStringList toRemove;
    QStringList toApply;
    for (auto it = m_virtualConfigs.constBegin(); it != m_virtualConfigs.constEnd(); ++it) {
        if (!configs.contains(it.key())) {
            toRemove.append(it.key());
        }
    }
    for (auto it = configs.constBegin(); it != configs.constEnd(); ++it) {
        toApply.append(it.key());
    }
    std::sort(toRemove.begin(), toRemove.end());
    std::sort(toApply.begin(), toApply.end());

    for (const QString& physId : std::as_const(toRemove)) {
        VirtualScreenConfig empty;
        empty.physicalScreenId = physId;
        if (!setVirtualScreenConfig(physId, empty)) {
            // Removal should never fail (setVirtualScreenConfig's empty-config
            // path is unconditional), but log if the contract ever shifts so
            // silent manager/store divergence doesn't mask it.
            qCWarning(lcPhosphorScreens) << "refreshVirtualConfigs: removal rejected for" << physId;
        }
    }
    for (const QString& physId : std::as_const(toApply)) {
        if (!setVirtualScreenConfig(physId, configs.value(physId))) {
            // Store accepted this payload but the manager (which shares the
            // same isValid() predicate by contract) rejected it. That's a
            // real divergence — warn loudly so it's debuggable instead of
            // looking like a phantom "store says VSs exist but manager
            // doesn't report them" bug at the daemon layer.
            qCWarning(lcPhosphorScreens)
                << "refreshVirtualConfigs: manager rejected config for" << physId
                << "— manager cache now diverges from the IConfigStore (check admission rules / cap parity)";
        }
    }
}

QStringList ScreenManager::effectiveScreenIds() const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();

    if (!m_effectiveScreenIdsDirty) {
        return m_cachedEffectiveScreenIds;
    }

    QStringList result;
    result.reserve(m_trackedScreens.size());
    for (const auto& tracked : std::as_const(m_trackedScreens)) {
        const QString physId = tracked.identifier;
        if (physId.isEmpty()) {
            // A tracked screen with no identifier carries no persistable ID
            // — skip it rather than emit an empty effective-screen entry
            // that no VS config or layout could ever key against. The
            // production source always derives at least a connector-name
            // identifier, so this only guards synthetic identity-less
            // screens.
            continue;
        }
        auto it = m_virtualConfigs.constFind(physId);
        if (it != m_virtualConfigs.constEnd() && it->hasSubdivisions()) {
            for (const auto& vs : it->screens) {
                result.append(vs.id);
            }
        } else {
            result.append(physId);
        }
    }

    m_cachedEffectiveScreenIds = result;
    m_effectiveScreenIdsDirty = false;
    return result;
}

QStringList ScreenManager::virtualScreenIdsFor(const QString& physicalScreenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    auto it = m_virtualConfigs.constFind(physicalScreenId);
    if (it != m_virtualConfigs.constEnd() && it->hasSubdivisions()) {
        QStringList ids;
        ids.reserve(it->screens.size());
        for (const auto& vs : it->screens) {
            ids.append(vs.id);
        }
        return ids;
    }
    return {physicalScreenId};
}

QRect ScreenManager::screenGeometry(const QString& screenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    ensureTopology();
    if (!m_topology.vsIdToFlatIndex.isEmpty()) {
        if (const auto vsIt = m_topology.vsIdToFlatIndex.constFind(screenId);
            vsIt != m_topology.vsIdToFlatIndex.constEnd()) {
            const QRect cached = m_topology.vsAbsGeoms[vsIt.value()];
            if (cached.isValid()) {
                // Resolved — clear any stale warn-once entry so a later,
                // genuinely-new miss on this id surfaces again.
                if (!m_warnedVirtualGeometryMisses.isEmpty()) {
                    m_warnedVirtualGeometryMisses.remove(screenId);
                }
                return cached;
            }
        }
    }
    if (isVirtualView(screenId)) {
        // Fallback for connector-keyed virtual configs whose key differs from
        // screen.identifier.
        if (!m_virtualConfigs.isEmpty()) {
            const QStringView physView = physicalIdView(screenId);
            const int pIdx = trackedScreenIndexFor(physView);
            if (pIdx >= 0) {
                const auto cfgIt = m_virtualConfigs.constFind(physView.toString());
                if (cfgIt != m_virtualConfigs.constEnd()) {
                    const QRect physGeom = m_topology.physGeoms[pIdx];
                    for (const auto& vs : cfgIt->screens) {
                        if (vs.id == screenId) {
                            const QRect absGeom = vs.absoluteGeometry(physGeom);
                            if (absGeom.isValid()) {
                                if (!m_warnedVirtualGeometryMisses.isEmpty()) {
                                    m_warnedVirtualGeometryMisses.remove(screenId);
                                }
                                return absGeom;
                            }
                            break;
                        }
                    }
                }
            }
        }
        if (!m_warnedVirtualGeometryMisses.contains(screenId)) {
            m_warnedVirtualGeometryMisses.insert(screenId);
            qCWarning(lcPhosphorScreens) << "screenGeometry: virtual screen" << screenId
                                         << "not found in cache, returning invalid geometry";
        }
        return QRect();
    }
    const int pIdx = trackedScreenIndexFor(screenId);
    return pIdx >= 0 ? m_topology.physGeoms[pIdx] : QRect();
}

QRect ScreenManager::screenAvailableGeometry(const QString& screenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    ensureTopology();
    auto intersectVirtual = [this, &screenId](const QRect& vsGeom, int pIdx) -> QRect {
        if (!vsGeom.isValid()) {
            return QRect();
        }
        if (pIdx < 0) {
            return vsGeom;
        }
        const QRect physAvail = actualAvailableGeometryByIndex(pIdx);
        const QRect result = vsGeom.intersected(physAvail);
        if (!result.isValid() || result.width() < MinUsableScreenDimension
            || result.height() < MinUsableScreenDimension) {
            qCWarning(lcPhosphorScreens) << "screenAvailableGeometry: panel leaves insufficient space in virtual screen"
                                         << screenId << "- intersection:" << result << "- using full virtual geometry";
            return vsGeom;
        }
        return result;
    };

    if (!m_topology.vsIdToFlatIndex.isEmpty()) {
        if (const auto vsIt = m_topology.vsIdToFlatIndex.constFind(screenId);
            vsIt != m_topology.vsIdToFlatIndex.constEnd()) {
            const int vidx = vsIt.value();
            const QRect vsGeom = m_topology.vsAbsGeoms[vidx];
            if (vsGeom.isValid() && !m_warnedVirtualGeometryMisses.isEmpty()) {
                m_warnedVirtualGeometryMisses.remove(screenId);
            }
            return intersectVirtual(vsGeom, m_topology.vsPhysIdx[vidx]);
        }
    }
    if (isVirtualView(screenId)) {
        const QRect vsGeom = screenGeometry(screenId);
        const int pIdx = vsGeom.isValid() ? trackedScreenIndexFor(physicalIdView(screenId)) : -1;
        return intersectVirtual(vsGeom, pIdx);
    }

    const int pIdx = trackedScreenIndexFor(screenId);
    return pIdx >= 0 ? actualAvailableGeometryByIndex(pIdx) : QRect();
}

PhysicalScreen ScreenManager::physicalScreenFor(const QString& screenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    ensureTopology();
    if (!m_topology.vsIdToFlatIndex.isEmpty()) {
        if (const auto vsIt = m_topology.vsIdToFlatIndex.constFind(screenId);
            vsIt != m_topology.vsIdToFlatIndex.constEnd()) {
            return m_trackedScreens[m_topology.vsPhysIdx[vsIt.value()]];
        }
    }
    const int pIdx = trackedScreenIndexFor(physicalIdView(screenId));
    return pIdx >= 0 ? m_trackedScreens[pIdx] : PhysicalScreen{};
}

bool ScreenManager::hasVirtualScreens(const QString& physicalScreenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    auto it = m_virtualConfigs.constFind(physicalScreenId);
    return it != m_virtualConfigs.constEnd() && it->hasSubdivisions();
}

VirtualScreenDef::PhysicalEdges ScreenManager::physicalEdgesFor(const QString& screenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    ensureTopology();
    if (!m_topology.vsIdToFlatIndex.isEmpty()) {
        if (const auto vsIt = m_topology.vsIdToFlatIndex.constFind(screenId);
            vsIt != m_topology.vsIdToFlatIndex.constEnd()) {
            return m_topology.vsEdges[vsIt.value()];
        }
    }
    if (m_virtualConfigs.isEmpty() || !isVirtualView(screenId)) {
        return {true, true, true, true};
    }
    const QString physId = PhosphorIdentity::VirtualScreenId::extractPhysicalId(screenId);
    const auto it = m_virtualConfigs.constFind(physId);
    if (it == m_virtualConfigs.constEnd()) {
        return {true, true, true, true};
    }
    for (const auto& vs : it->screens) {
        if (vs.id == screenId) {
            return vs.physicalEdges();
        }
    }
    return {true, true, true, true};
}

QString ScreenManager::virtualScreenAt(const QPoint& globalPos, const QString& physicalScreenId) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    ensureTopology();
    if (!physicalScreenId.isEmpty()) {
        const int physCount = static_cast<int>(m_trackedScreens.size());
        for (int i = 0; i < physCount; ++i) {
            if (m_trackedScreens[i].identifier == physicalScreenId) {
                const int count = m_topology.physVsCount[i];
                if (count > 0) {
                    const int hit = findVirtualScreenInSlice(m_topology.vsAbsGeoms.constData(),
                                                             m_topology.physVsOffset[i], count, globalPos);
                    return hit >= 0 ? m_topology.vsIds[hit] : QString();
                }
                return {};
            }
        }
    }
    const int pIdx = trackedScreenIndexFor(physicalScreenId);
    return pIdx >= 0 ? virtualScreenAtWithScreen(globalPos, physicalScreenId, m_trackedScreens[pIdx]) : QString();
}

QString ScreenManager::virtualScreenAtWithScreen(const QPoint& globalPos, const QString& physicalScreenId,
                                                 const PhysicalScreen& screen) const
{
    auto it = m_virtualConfigs.constFind(physicalScreenId);
    if (it == m_virtualConfigs.constEnd() || !screen.isValid()) {
        return {};
    }
    const QRect physGeom = screen.geometry;
    for (const auto& vs : it->screens) {
        if (containsExclusive(vs.absoluteGeometry(physGeom), globalPos)) {
            return vs.id;
        }
    }
    QString nearestId;
    qint64 minDist = std::numeric_limits<qint64>::max();
    for (const auto& vs : it->screens) {
        const qint64 dist = edgeDistance(vs.absoluteGeometry(physGeom), globalPos);
        if (dist < minDist) {
            minDist = dist;
            nearestId = vs.id;
        }
    }
    return nearestId;
}

QString ScreenManager::effectiveScreenAt(const QPoint& globalPos) const
{
    PS_SCREEN_MANAGER_ASSERT_GUI_THREAD();
    ensureTopology();
    const int physCount = static_cast<int>(m_topology.physGeoms.size());
    const QRect* physGeoms = m_topology.physGeoms.constData();
    for (int i = 0; i < physCount; ++i) {
        // Exclusive-right containment (shared helper) to match VS lookup
        // semantics — a point on the boundary between two adjacent physical
        // screens belongs to the screen whose origin is that pixel, never
        // both. QRect::contains() is inclusive on all four edges, which
        // would pick the first screen in iteration order and hide layout
        // bugs where two screens share an edge.
        if (!containsExclusive(physGeoms[i], globalPos)) {
            continue;
        }
        const int vsCount = m_topology.physVsCount[i];
        if (vsCount > 0) {
            const int hit = findVirtualScreenInSlice(m_topology.vsAbsGeoms.constData(), m_topology.physVsOffset[i],
                                                     vsCount, globalPos);
            if (hit >= 0) {
                return m_topology.vsIds[hit];
            }
        }
        return m_trackedScreens[i].identifier;
    }
    return {};
}

void ScreenManager::invalidateVirtualGeometryCache(const QString& physicalScreenId) const
{
    m_topologyDirty = true;
    m_pixelSizesDirty = true;
    if (m_warnedVirtualGeometryMisses.isEmpty()) {
        return;
    }
    if (physicalScreenId.isEmpty()) {
        m_warnedVirtualGeometryMisses.clear();
        return;
    }
    auto wit = m_warnedVirtualGeometryMisses.begin();
    while (wit != m_warnedVirtualGeometryMisses.end()) {
        if (physicalIdView(*wit) == physicalScreenId) {
            wit = m_warnedVirtualGeometryMisses.erase(wit);
        } else {
            ++wit;
        }
    }
}

} // namespace PhosphorScreens
