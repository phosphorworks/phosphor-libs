// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorLayer/IScreenProvider.h>
#include <PhosphorLayer/SurfaceConfig.h>
#include <PhosphorLayer/SurfaceFactory.h>
#include <PhosphorLayer/phosphorlayer_export.h>

#include <QList>
#include <QObject>
#include <QPointer>
#include <QScreen>
#include <QSet>

#include <functional>
#include <type_traits>
#include <utility>

namespace PhosphorLayer {

class Surface;

/**
 * @brief Per-screen bookkeeping for surfaces with AllScreens affinity.
 *
 * Template parameter lets consumers subclass Surface and keep their type
 * through the API:
 * @code
 *     class PhosphorOverlaySurface : public Surface { ... };
 *     ScreenSurfaceRegistry<PhosphorOverlaySurface> reg(factory, screens);
 *     auto* s = reg.surfaceForScreen(myScreen);  // typed as PhosphorOverlaySurface*
 * @endcode
 *
 * The registry does NOT listen to screensChanged itself — that is the
 * TopologyCoordinator's job. Consumers that want topology response wire
 * a coordinator to one or more registries.
 *
 * Header-only: the template instantiation is trivially small and keeping
 * it inline lets consumer subclasses bind their type without generating
 * library exports for every combination.
 *
 * @note **Status (v0.1):** not yet used by the reference consumer
 * (Phosphor OverlayService, which tracks per-screen state in its own
 * QHash keyed by virtual-screen id). The registry is a public primitive
 * for consumers whose per-screen state maps cleanly to physical QScreen*.
 * Its API is covered by unit tests but has no production integration yet;
 * treat behavioral details (iteration order, pointer identity
 * across createForAllScreens calls) as subject to change until the first
 * real consumer lands.
 */
template<typename SurfaceT = Surface>
class ScreenSurfaceRegistry
{
    static_assert(std::is_base_of_v<Surface, SurfaceT>, "SurfaceT must derive from PhosphorLayer::Surface");

public:
    /// Per-screen builder. Receives the target screen; returns a new Surface
    /// (or subclass) bound to it. Nullptr return is permitted — the registry
    /// skips that screen without logging.
    using Builder = std::function<SurfaceT*(QScreen*)>;

    ScreenSurfaceRegistry(SurfaceFactory* factory, IScreenProvider* screens)
        : m_factory(factory)
        , m_screens(screens)
    {
    }
    ~ScreenSurfaceRegistry()
    {
        clear();
    }

    ScreenSurfaceRegistry(const ScreenSurfaceRegistry&) = delete;
    ScreenSurfaceRegistry& operator=(const ScreenSurfaceRegistry&) = delete;

    /**
     * @brief Create one Surface per screen reported by the provider.
     *
     * Takes a Builder because SurfaceConfig is move-only (contentItem) and
     * per-screen context often differs (screen name, geometry, etc.).
     * Passing a builder is strictly more flexible than cloning a single
     * config, and gives the consumer a natural place to inject per-screen
     * context properties.
     *
     * Idempotent: re-running with the same screen set is a no-op.
     * Screens that already have an entry keep their existing surface; new
     * screens get a freshly-built one.
     */
    QList<SurfaceT*> createForAllScreens(Builder builder);

    /// Diff-sync against the provider's current screen list. Destroys
    /// surfaces for removed screens; calls @p builder for newly-added ones.
    /// Emits no signals — consumers listen to their surfaces directly.
    void syncToScreens(Builder builder);

    /// Drop all tracked surfaces (deleteLater on each, clear tracked entries).
    void clear();

    /// Register an externally-created Surface under @p screen.
    /// Useful when a consumer subclasses Surface and constructs it itself.
    ///
    /// **Ownership:** the registry becomes the owner-of-record for the
    /// adopted surface. `clear()` / `syncToScreens` will schedule
    /// `deleteLater()` on the stored pointer. QPointer's auto-nulling +
    /// Qt's DeferredDelete coalescing make this safe even when the surface
    /// is ALSO reachable through a parent QObject that's about to destroy
    /// it — the second delete-event becomes a no-op.
    ///
    /// If @p screen already has a registered surface, the prior surface is
    /// scheduled for deletion unless it is the same object as @p surface
    /// (re-adopt is an idempotent no-op).
    void adoptSurface(QScreen* screen, SurfaceT* surface);

    SurfaceT* surfaceForScreen(QScreen* screen) const;
    QList<SurfaceT*> surfaces() const;

    SurfaceFactory* factory() const noexcept
    {
        return m_factory;
    }
    IScreenProvider* screenProvider() const noexcept
    {
        return m_screens;
    }

private:
    qsizetype indexOfScreen(QScreen* screen) const noexcept
    {
        const qsizetype count = m_screenKeys.size();
        for (qsizetype i = 0; i < count; ++i) {
            if (m_screenKeys.at(i) == screen) {
                return i;
            }
        }
        return -1;
    }

    void appendEntry(QScreen* screen, SurfaceT* surface)
    {
        if (m_screenKeys.size() == m_screenKeys.capacity() || m_surfaces.size() == m_surfaces.capacity()
            || m_liveSurfaces.size() == m_liveSurfaces.capacity()) {
            const qsizetype curCap =
                qMax(m_screenKeys.capacity(), qMax(m_surfaces.capacity(), m_liveSurfaces.capacity()));
            const qsizetype nextCap = curCap == 0 ? 4 : curCap * 2;
            m_screenKeys.reserve(nextCap);
            m_surfaces.reserve(nextCap);
            m_liveSurfaces.reserve(nextCap);
        }
        m_screenKeys.append(screen);
        m_surfaces.append(QPointer<SurfaceT>(surface));
        m_liveSurfaces.append(surface);
    }

    void swapAndPopAt(qsizetype idx)
    {
        const qsizetype last = m_screenKeys.size() - 1;
        if (idx != last) {
            m_screenKeys[idx] = m_screenKeys.at(last);
            m_surfaces[idx] = std::move(m_surfaces[last]);
            m_liveSurfaces[idx] = m_liveSurfaces.at(last);
        }
        m_screenKeys.pop_back();
        m_surfaces.pop_back();
        m_liveSurfaces.pop_back();
    }

    SurfaceFactory* m_factory;
    IScreenProvider* m_screens;
    // Dense parallel SoA arrays indexed by screen slot.
    // All three lists stay aligned 1:1. m_liveSurfaces enables O(1) CoW
    // returns from surfaces() whenever no surface was destroyed externally.
    QList<QScreen*> m_screenKeys;
    QList<QPointer<SurfaceT>> m_surfaces;
    QList<SurfaceT*> m_liveSurfaces;
};

// ── Template implementations ───────────────────────────────────────────

template<typename SurfaceT>
QList<SurfaceT*> ScreenSurfaceRegistry<SurfaceT>::createForAllScreens(Builder builder)
{
    QList<SurfaceT*> out;
    if (!m_screens) {
        return out;
    }
    const auto list = m_screens->screens();
    out.reserve(list.size());
    for (QScreen* s : list) {
        const qsizetype idx = indexOfScreen(s);
        if (idx >= 0) {
            if (SurfaceT* live = m_surfaces.at(idx).data()) {
                out.append(live);
                continue;
            }
            // Prune a stale QPointer after external destruction so the builder
            // replaces it cleanly.
            swapAndPopAt(idx);
        }
        SurfaceT* surface = builder ? builder(s) : nullptr;
        if (surface) {
            adoptSurface(s, surface);
            out.append(surface);
        }
    }
    return out;
}

template<typename SurfaceT>
void ScreenSurfaceRegistry<SurfaceT>::syncToScreens(Builder builder)
{
    if (!m_screens) {
        return;
    }
    const auto current = m_screens->screens();
    // Avoid allocating a QSet for typical multi-monitor counts (up to 32 screens).
    // Past 32 screens, spill to a QSet to keep membership checks O(1).
    QSet<QScreen*> currentSet;
    const bool useSet = current.size() > 32;
    if (useSet) {
        currentSet.reserve(current.size());
        for (QScreen* s : current) {
            currentSet.insert(s);
        }
    }
    const auto isCurrentScreen = [&](QScreen* s) {
        return useSet ? currentSet.contains(s) : current.contains(s);
    };

    // Single compaction pass: remove entries for removed screens and entries
    // whose QPointer auto-nulled after external destruction.
    for (qsizetype i = m_screenKeys.size() - 1; i >= 0; --i) {
        SurfaceT* live = m_surfaces.at(i).data();
        if (!isCurrentScreen(m_screenKeys.at(i))) {
            if (live) {
                live->deleteLater();
            }
            swapAndPopAt(i);
        } else if (!live) {
            swapAndPopAt(i);
        }
    }

    for (QScreen* s : current) {
        const qsizetype idx = indexOfScreen(s);
        if (idx >= 0) {
            if (!m_surfaces.at(idx).isNull()) {
                continue;
            }
            swapAndPopAt(idx);
        }
        SurfaceT* surface = builder ? builder(s) : nullptr;
        if (surface) {
            adoptSurface(s, surface);
        }
    }
}

template<typename SurfaceT>
void ScreenSurfaceRegistry<SurfaceT>::clear()
{
    QList<QPointer<SurfaceT>> toDelete = std::move(m_surfaces);
    m_screenKeys.clear();
    m_surfaces.clear();
    m_liveSurfaces.clear();
    for (const auto& ptr : std::as_const(toDelete)) {
        if (SurfaceT* s = ptr.data()) {
            s->deleteLater();
        }
    }
}

template<typename SurfaceT>
void ScreenSurfaceRegistry<SurfaceT>::adoptSurface(QScreen* screen, SurfaceT* surface)
{
    // Registry becomes the owner-of-record. Schedule deleteLater() on a
    // displaced surface so replacing an entry never leaks.
    const qsizetype idx = indexOfScreen(screen);
    if (idx >= 0) {
        SurfaceT* prior = m_surfaces.at(idx).data();
        if (prior && prior == surface) {
            return;
        }
        if (prior) {
            prior->deleteLater();
        }
        if (!surface) {
            swapAndPopAt(idx);
            return;
        }
        m_surfaces[idx] = QPointer<SurfaceT>(surface);
        m_liveSurfaces[idx] = surface;
        return;
    }
    if (surface) {
        appendEntry(screen, surface);
    }
}

template<typename SurfaceT>
SurfaceT* ScreenSurfaceRegistry<SurfaceT>::surfaceForScreen(QScreen* screen) const
{
    const qsizetype idx = indexOfScreen(screen);
    return (idx >= 0) ? m_surfaces.at(idx).data() : nullptr;
}

template<typename SurfaceT>
QList<SurfaceT*> ScreenSurfaceRegistry<SurfaceT>::surfaces() const
{
    const qsizetype count = m_surfaces.size();
    for (qsizetype i = 0; i < count; ++i) {
        if (m_surfaces.at(i).isNull()) {
            QList<SurfaceT*> out;
            out.reserve(count);
            for (qsizetype j = 0; j < count; ++j) {
                if (SurfaceT* s = m_surfaces.at(j).data()) {
                    out.append(s);
                }
            }
            return out;
        }
    }
    return m_liveSurfaces;
}

} // namespace PhosphorLayer
