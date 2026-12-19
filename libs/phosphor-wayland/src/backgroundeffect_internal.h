// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <cstdint>
#include <vector>

struct wl_display;
struct wl_registry;
struct ext_background_effect_manager_v1;

namespace PhosphorWayland {

/// The ext_background_effect_manager_v1 global of one Wayland connection, and
/// the capabilities the compositor last sent for it. Plain data with one
/// owner, which keeps it at a stable address while it is bound: it is the
/// user data of its manager proxy.
struct BackgroundEffectBinding
{
    struct wl_display* display = nullptr;
    /// The registry that binds the manager: the registry of the last global
    /// that addBackgroundEffectGlobal() got. Its reader owns it.
    struct wl_registry* registry = nullptr;
    struct ext_background_effect_manager_v1* manager = nullptr;
    uint32_t managerName = 0;
    /// Each manager global the compositor advertises, as {name, version}.
    /// The first one is bound, and the next one takes over when the
    /// compositor removes it.
    struct Advertised
    {
        uint32_t name = 0;
        uint32_t version = 0;
    };
    std::vector<Advertised> advertised;
    /// The `ext_background_effect_manager_v1.capability` flags. 0 until the
    /// compositor sends any, and while no manager is bound.
    uint32_t capabilities = 0;
    /// Whether the bound manager has sent its capabilities. The compositor
    /// sends them after each bind, so this is false for a short time after a
    /// bind and after a second global takes over.
    bool capabilitiesKnown = false;
    /// Goes up with each bind, so that an effect object made from an earlier
    /// manager is known even when the new proxy has the same address.
    uint64_t generation = 0;
    /// Called on the dispatching thread after the bound manager is removed or
    /// the compositor sends its capabilities.
    void (*changed)(void* data) = nullptr;
    void* changedData = nullptr;
};

/// Track the global on @p display through a registry that another owner
/// reads, such as Qt's: that owner passes each global to
/// addBackgroundEffectGlobal() and removeBackgroundEffectGlobal(). Nothing
/// is sent, so nothing waits for the compositor. A null display leaves the
/// binding inert. A binding that is still bound first destroys its manager
/// on its old display without a flush, so that display must still be
/// connected. For a connection that Qt closed or left, call
/// abandonBackgroundEffect() first. Calls no `changed`.
void attachBackgroundEffect(BackgroundEffectBinding& binding, struct wl_display* display);

/// A global that @p registry announced. Records a manager global, and binds
/// it when no manager is bound. The capabilities that answer the bind call
/// `changed` when they arrive. Calls no `changed` itself.
void addBackgroundEffectGlobal(BackgroundEffectBinding& binding, struct wl_registry* registry, uint32_t name,
                               const char* interface, uint32_t version);

/// The compositor removed global @p name. When it is the bound manager, the
/// next advertised one takes over, and `changed` is called only when none
/// does. On a connection with an error (Qt removes every global so when it
/// reconnects) the binding is abandoned instead, with no call on the
/// connection and no `changed`.
void removeBackgroundEffectGlobal(BackgroundEffectBinding& binding, uint32_t name);

/// Destroy the proxies of @p binding and clear it. Calls no `changed`.
void releaseBackgroundEffect(BackgroundEffectBinding& binding);

/// Clear @p binding without a request on its connection, for a connection
/// that broke and that Qt never reads again after it reconnects. Its proxies
/// stay with that connection, and their user data is cleared, which touches
/// only client memory. Calls no `changed`.
void abandonBackgroundEffect(BackgroundEffectBinding& binding);

/// The bound manager when the compositor reports the blur capability, else
/// null.
[[nodiscard]] struct ext_background_effect_manager_v1* blurManager(const BackgroundEffectBinding& binding);

/// What the binding knows about blur now.
enum class BlurSupport {
    /// No manager, or a manager without the blur capability.
    Unsupported,
    /// A manager is bound, and its capabilities have not arrived yet.
    Unknown,
    /// The bound manager has the blur capability.
    Supported,
};
[[nodiscard]] BlurSupport blurSupport(const BackgroundEffectBinding& binding);

} // namespace PhosphorWayland
