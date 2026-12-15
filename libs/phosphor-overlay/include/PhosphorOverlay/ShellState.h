// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

// Per-screen state owned by ShellHost.
//
// Holds the shell-side bookkeeping for one screen: the layer-shell
// wl_surface, its QQuickWindow, the QScreen pointer the shell was
// constructed against, and the slot-Item map keyed by slot name.
//
// Consumer-specific per-screen state (e.g. content geometry,
// per-content sentinels) lives in the consumer's parallel per-screen
// map; ShellState only owns what the library mechanism owns.
//
// Mechanism pointers (shellSurface / shellWindow / physScreen) are
// readable via accessors but not writable from outside the library -
// only ShellHost (friended) writes them at create / destroy time.
// The slot map stays public because PostCreateCallback consumers
// populate it with their slot vocabulary at shell-attach time.

#include <PhosphorOverlay/SlotEntry.h>
#include <PhosphorOverlay/phosphoroverlay_export.h>

#include <QHash>
#include <QMetaObject>
#include <QString>

#include <cstdint>

class QQuickItem;
class QQuickWindow;
class QScreen;

namespace PhosphorLayer {
class Surface;
}

namespace PhosphorOverlay {

class ShellHost;

class PHOSPHOROVERLAY_EXPORT ShellState
{
public:
    ShellState() = default;
    // Non-copyable and non-movable. OverlayShellStore owns each ShellState
    // through std::unique_ptr<ShellState>, and consumers cache borrowed
    // references via ShellHost::getOrCreateStateFor. Blocking copies at
    // compile time prevents accidental shallow copies of pointers and slots.
    ShellState(const ShellState&) = delete;
    ShellState(ShellState&&) = delete;
    ShellState& operator=(const ShellState&) = delete;
    ShellState& operator=(ShellState&&) = delete;

    /// The layer-shell wl_surface backing this screen's overlay shell.
    /// Lifetime is managed by the Qt parent chain (the Surface is a
    /// QObject parented inside the SurfaceManager / consumer-owned
    /// engine), but ShellHost::destroyShell schedules `deleteLater()`
    /// explicitly so the wl_surface unmaps deterministically rather
    /// than at random parent-dtor time. nullptr means the shell has
    /// not been created yet (or was torn down and not yet re-created).
    PhosphorLayer::Surface* shellSurface() const
    {
        return m_shellSurface;
    }

    /// The QQuickWindow hosting the shell's QML scene tree. Cached to avoid
    /// repeated `shellSurface->window()` calls in the hot per-show path. Set
    /// at create-time and re-read from the surface on every cached-live
    /// `ShellHost::ensureShell`, so a future Surface that swapped its window
    /// across a transport reattach would not strand a stale one here.
    QQuickWindow* shellWindow() const
    {
        return m_shellWindow;
    }

    /// The root QQuickItem of an Item-rooted shell QML scene, or nullptr for
    /// a Window-rooted shell. Cached from Surface::rootItem() alongside
    /// shellWindow() so consumers read slot aliases and connect shell signals
    /// on the Item root when running with a host-created QQuickWindow.
    QQuickItem* shellRoot() const
    {
        return m_shellRoot;
    }

    /// The physical QScreen the shell was constructed against. Used by
    /// hot-plug rekey logic to confirm the same monitor underlies the
    /// new key.
    QScreen* physScreen() const
    {
        return m_physScreen;
    }

    /// Per-content slot entries keyed by slot name (e.g. "osd",
    /// "snapAssist", "layoutPicker", "zoneSelector", "cheatsheet",
    /// "mainOverlay").
    /// Each entry holds the slot's QQuickItem (borrowed; owned by the
    /// shell QQuickWindow's scene graph) plus the @c PhosphorLayer::Role
    /// the slot's SurfaceAnimator show/hide leg targets. Populated by
    /// the consumer's post-create callback and consumed by
    /// @c ShellHost::hideSlot to drive the animator without the consumer
    /// re-specifying the role at each call.
    QHash<QString, SlotEntry> slots;

private:
    friend class ShellHost;
    /// Raw, not QPointer, and the host nulls them explicitly in
    /// `ShellHost::destroyShell`. That is the whole ownership story, so the
    /// consumer owes the host one rule: a Surface handed to the SurfaceFactory
    /// must not be destroyed behind the host's back. Route every teardown
    /// through destroyShell / removeState, and the fields can never be stale.
    PhosphorLayer::Surface* m_shellSurface = nullptr;
    QQuickWindow* m_shellWindow = nullptr;
    QQuickItem* m_shellRoot = nullptr;
    QScreen* m_physScreen = nullptr;
    /// First-frame tracking connections for the keyboard grab (see
    /// ShellHost::syncSurfaceState). OverlayShellStore::hotStates() holds
    /// the hot awaiting and deferred flags. Both connections drop on
    /// destroyShell, and the monotonic epochs reject stale queued deliveries.
    QMetaObject::Connection m_surfaceStateWatch;
    QMetaObject::Connection m_firstFrameWatch;
    uint64_t m_surfaceEpoch = 0;
    uint64_t m_frameWatchEpoch = 0;
};

} // namespace PhosphorOverlay
