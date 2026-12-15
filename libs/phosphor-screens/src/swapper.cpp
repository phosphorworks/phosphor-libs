// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorScreens/Swapper.h"

#include "PhosphorScreens/IConfigStore.h"
#include "PhosphorScreens/VirtualScreen.h"
#include "screenslogging.h"

#include <PhosphorGeometry/DirectionalNeighbor.h>
#include <PhosphorIdentity/VirtualScreenId.h>

#include <QPointF>
#include <QRectF>
#include <QStringLiteral>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace PhosphorScreens {

namespace {

// Match VirtualScreenDef::Tolerance so collinearity detection stays
// consistent with the rest of the codebase's float comparison policy.
constexpr qreal kCollinearEpsilon = VirtualScreenDef::Tolerance;
constexpr int kSwapperStackCap = 16;

/// Build a clockwise ring order for the given virtual screen defs into @p order.
/// Precomputes the sort key once per screen so @c std::stable_sort never repeats
/// @c std::atan2 inside its comparator.
void computeCwRingOrder(const QVector<VirtualScreenDef>& screens, int* order, qreal* keys)
{
    const int n = static_cast<int>(screens.size());
    Q_ASSERT(n > 0);
    if (n <= 0) {
        return;
    }

    for (int i = 0; i < n; ++i) {
        order[i] = i;
    }

    bool collinearY = true;
    bool collinearX = true;
    const QPointF c0 = screens[0].region.center();
    const qreal y0 = c0.y();
    const qreal x0 = c0.x();
    QPointF centroidSum(0.0, 0.0);
    for (int i = 0; i < n; ++i) {
        const QPointF c = screens[i].region.center();
        centroidSum += c;
        if (std::abs(c.y() - y0) > kCollinearEpsilon) {
            collinearY = false;
        }
        if (std::abs(c.x() - x0) > kCollinearEpsilon) {
            collinearX = false;
        }
    }

    if (collinearY) {
        for (int i = 0; i < n; ++i) {
            keys[i] = screens[i].region.center().x();
        }
    } else if (collinearX) {
        for (int i = 0; i < n; ++i) {
            keys[i] = screens[i].region.center().y();
        }
    } else {
        const QPointF centroid = centroidSum / static_cast<qreal>(n);
        for (int i = 0; i < n; ++i) {
            const QPointF p = screens[i].region.center() - centroid;
            qreal a = std::atan2(p.x(), -p.y());
            if (a < 0.0) {
                a += 2.0 * M_PI;
            }
            keys[i] = a;
        }
    }

    std::stable_sort(order, order + n, [keys](int a, int b) {
        return keys[a] < keys[b];
    });
}

} // namespace

VirtualScreenSwapper::VirtualScreenSwapper(IConfigStore* store)
    : m_store(store)
{
    Q_ASSERT(store);
}

VirtualScreenSwapper::Result VirtualScreenSwapper::swapInDirection(const QString& currentVirtualScreenId,
                                                                   const QString& direction)
{
    if (!PhosphorIdentity::VirtualScreenId::isVirtual(currentVirtualScreenId)) {
        qCDebug(lcPhosphorScreens) << "VirtualScreenSwapper::swapInDirection: current id is not virtual:"
                                   << currentVirtualScreenId;
        return Result::NotVirtual;
    }
    // Parse + validate the direction through the shared geometry parser (single
    // source of truth — the same tokens directionalNeighbor consumes). An unknown
    // token is InvalidDirection, checked here so the error precedence matches the
    // original (a bad direction is reported before subdivision / membership).
    const auto dir = PhosphorGeometry::directionFromString(direction);
    if (!dir.has_value()) {
        qCDebug(lcPhosphorScreens) << "VirtualScreenSwapper::swapInDirection: invalid direction:" << direction;
        return Result::InvalidDirection;
    }

    // Release-build pair of the ctor's Q_ASSERT(store). The class is exported
    // with a public constructor, so an out-of-tree consumer can reach it with a
    // null store; in-tree DBusScreenAdaptor already checks m_configStore before
    // constructing us. NoConfigStore is the enum's own documented answer for
    // "no store to talk to" — the adaptor surfaces it today, and this makes the
    // swapper itself answer the same way instead of dereferencing.
    if (!m_store) {
        return Result::NoConfigStore;
    }

    const QString physId = PhosphorIdentity::VirtualScreenId::extractPhysicalId(currentVirtualScreenId);
    VirtualScreenConfig cfg = m_store->get(physId);
    if (cfg.screens.size() < 2) {
        return Result::NoSubdivision;
    }

    const int count = static_cast<int>(cfg.screens.size());
    std::array<QRectF, kSwapperStackCap> stackRegions{};
    QVector<QRectF> heapRegions;
    QRectF* regionsPtr = stackRegions.data();
    if (count > kSwapperStackCap) {
        heapRegions.resize(count);
        regionsPtr = heapRegions.data();
    }

    int currentIndex = -1;
    for (int i = 0; i < count; ++i) {
        regionsPtr[i] = cfg.screens[i].region;
        if (cfg.screens[i].id == currentVirtualScreenId) {
            currentIndex = i;
        }
    }
    if (currentIndex < 0) {
        qCDebug(lcPhosphorScreens) << "VirtualScreenSwapper::swapInDirection: current VS not in config:"
                                   << currentVirtualScreenId;
        return Result::UnknownVirtualScreen;
    }

    // The shared geometric selector (half-plane filter → perpendicular-overlap
    // preference → nearest edge gap → deterministic tie-break) is the same
    // primitive zone and autotile-window navigation use, so virtual-screen swap
    // ranks neighbors identically. directionalNeighbor skips the rect sharing
    // the focus center, so passing the full region span (including the current
    // one) is safe.
    const std::span<const QRectF> regionSpan(regionsPtr, static_cast<size_t>(count));
    const int targetIndex = PhosphorGeometry::directionalNeighbor(regionsPtr[currentIndex], regionSpan, *dir);
    if (targetIndex < 0) {
        qCDebug(lcPhosphorScreens) << "VirtualScreenSwapper::swapInDirection: no adjacent VS in direction" << direction;
        return Result::NoSiblingInDirection;
    }

    if (targetIndex == currentIndex || cfg.screens[targetIndex].id == currentVirtualScreenId) {
        return Result::SwapFailed;
    }
    std::swap(cfg.screens[currentIndex].region, cfg.screens[targetIndex].region);

    if (!m_store->save(physId, cfg)) {
        return Result::SettingsRejected;
    }
    return Result::Ok;
}

VirtualScreenSwapper::Result VirtualScreenSwapper::rotate(const QString& physicalScreenId, bool clockwise)
{
    if (physicalScreenId.isEmpty() || PhosphorIdentity::VirtualScreenId::isVirtual(physicalScreenId)) {
        qCDebug(lcPhosphorScreens) << "VirtualScreenSwapper::rotate: invalid physicalScreenId:" << physicalScreenId;
        return Result::NotVirtual;
    }

    // Release-build pair of the ctor's Q_ASSERT(store) — see swapInDirection.
    if (!m_store) {
        return Result::NoConfigStore;
    }

    VirtualScreenConfig cfg = m_store->get(physicalScreenId);
    const int n = static_cast<int>(cfg.screens.size());
    if (n < 2) {
        return Result::NoSubdivision;
    }

    // Guard against unvalidated configs with duplicate virtual screen IDs.
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (cfg.screens[i].id == cfg.screens[j].id) {
                return Result::SwapFailed;
            }
        }
    }

    std::array<int, kSwapperStackCap> stackOrder{};
    std::array<qreal, kSwapperStackCap> stackKeys{};
    std::array<QRectF, kSwapperStackCap> stackSaved{};
    QVector<int> heapOrder;
    QVector<qreal> heapKeys;
    QVector<QRectF> heapSaved;
    int* order = stackOrder.data();
    qreal* keys = stackKeys.data();
    QRectF* saved = stackSaved.data();
    if (n > kSwapperStackCap) {
        heapOrder.resize(n);
        heapKeys.resize(n);
        heapSaved.resize(n);
        order = heapOrder.data();
        keys = heapKeys.data();
        saved = heapSaved.data();
    }

    computeCwRingOrder(cfg.screens, order, keys);
    for (int i = 0; i < n; ++i) {
        saved[i] = cfg.screens[order[i]].region;
    }
    for (int i = 0; i < n; ++i) {
        const int src = clockwise ? (i + 1) % n : (i - 1 + n) % n;
        cfg.screens[order[i]].region = saved[src];
    }

    if (!m_store->save(physicalScreenId, cfg)) {
        return Result::SettingsRejected;
    }
    return Result::Ok;
}

QString VirtualScreenSwapper::reasonString(Result result)
{
    switch (result) {
    case Result::Ok:
        return QString();
    case Result::NotVirtual:
        return QStringLiteral("not_virtual");
    case Result::NoSubdivision:
        return QStringLiteral("no_subdivision");
    case Result::UnknownVirtualScreen:
        return QStringLiteral("unknown_vs");
    case Result::NoSiblingInDirection:
        return QStringLiteral("no_sibling");
    case Result::InvalidDirection:
        return QStringLiteral("invalid_direction");
    case Result::SwapFailed:
        return QStringLiteral("swap_failed");
    case Result::SettingsRejected:
        return QStringLiteral("settings_rejected");
    case Result::NoConfigStore:
        return QStringLiteral("no_config_store");
    }
    return QString();
}

} // namespace PhosphorScreens
