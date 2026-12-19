// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "backgroundeffect_internal.h"

#include "qpa/background_effect_protocol.h"

#include <QLoggingCategory>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>

Q_LOGGING_CATEGORY(lcBackgroundEffectBinding, "phosphorwayland.backgroundeffect.binding")

namespace PhosphorWayland {

namespace {

constexpr uint32_t kMaxManagerVersion = 1;

void notifyChanged(BackgroundEffectBinding& binding)
{
    if (binding.changed) {
        binding.changed(binding.changedData);
    }
}

void handleCapabilities(void* data, struct ext_background_effect_manager_v1* manager, uint32_t flags)
{
    auto* binding = static_cast<BackgroundEffectBinding*>(data);
    if (!binding || manager != binding->manager) {
        return;
    }
    binding->capabilities = flags;
    binding->capabilitiesKnown = true;
    qCDebug(lcBackgroundEffectBinding) << "ext_background_effect_manager_v1 capabilities" << flags;
    notifyChanged(*binding);
}

const struct ext_background_effect_manager_v1_listener s_managerListener = {
    .capabilities = &handleCapabilities,
};

void destroyManager(BackgroundEffectBinding& binding)
{
    if (!binding.manager) {
        return;
    }
    // The per-surface objects made from it stay valid on their own.
    wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(binding.manager), nullptr);
    ext_background_effect_manager_v1_destroy(binding.manager);
    binding.manager = nullptr;
    binding.managerName = 0;
    binding.capabilities = 0;
    binding.capabilitiesKnown = false;
}

/// Bind the first advertised global, if any. No manager is bound yet.
void bindAdvertised(BackgroundEffectBinding& binding)
{
    if (!binding.registry || binding.advertised.empty()) {
        return;
    }
    const BackgroundEffectBinding::Advertised global = binding.advertised.front();
    const uint32_t bindVersion = std::min(global.version, kMaxManagerVersion);
    binding.manager = static_cast<struct ext_background_effect_manager_v1*>(
        wl_registry_bind(binding.registry, global.name, &ext_background_effect_manager_v1_interface, bindVersion));
    if (!binding.manager) {
        qCWarning(lcBackgroundEffectBinding) << "Failed to bind ext_background_effect_manager_v1";
        return;
    }
    ext_background_effect_manager_v1_add_listener(binding.manager, &s_managerListener, &binding);
    binding.managerName = global.name;
    binding.capabilities = 0;
    binding.capabilitiesKnown = false;
    ++binding.generation;
    qCDebug(lcBackgroundEffectBinding).nospace() << "Bound ext_background_effect_manager_v1 v" << bindVersion;
}

/// Destroy the proxies of @p binding and clear it, with a flush of its
/// display when @p flush is true.
void release(BackgroundEffectBinding& binding, bool flush)
{
    destroyManager(binding);
    binding.registry = nullptr;
    if (binding.display && flush) {
        wl_display_flush(binding.display);
    }
    binding.display = nullptr;
    binding.advertised.clear();
}

} // namespace

void attachBackgroundEffect(BackgroundEffectBinding& binding, struct wl_display* display)
{
    release(binding, false);
    binding.display = display;
}

void addBackgroundEffectGlobal(BackgroundEffectBinding& binding, struct wl_registry* registry, uint32_t name,
                               const char* interface, uint32_t version)
{
    if (!binding.display || !registry || !interface || version == 0
        || std::strcmp(interface, ext_background_effect_manager_v1_interface.name) != 0) {
        return;
    }
    binding.advertised.push_back({name, version});
    if (binding.manager) {
        return;
    }
    binding.registry = registry;
    // Blur is still unsupported until the capabilities arrive, so this
    // changes nothing yet that a caller can see.
    bindAdvertised(binding);
    wl_display_flush(binding.display);
}

void removeBackgroundEffectGlobal(BackgroundEffectBinding& binding, uint32_t name)
{
    if (!binding.display) {
        return;
    }
    if (wl_display_get_error(binding.display) != 0) {
        // The connection broke: no request can go on it any more, and Qt
        // never reads it again after it reconnects.
        qCDebug(lcBackgroundEffectBinding) << "Connection broke. Abandoning the background effect binding";
        abandonBackgroundEffect(binding);
        return;
    }
    std::erase_if(binding.advertised, [name](const BackgroundEffectBinding::Advertised& global) {
        return global.name == name;
    });
    if (!binding.manager || name != binding.managerName) {
        return;
    }
    qCDebug(lcBackgroundEffectBinding) << "ext_background_effect_manager_v1 global removed";
    destroyManager(binding);
    bindAdvertised(binding);
    wl_display_flush(binding.display);
    // A replacement reports its capabilities next, and that event calls
    // `changed`. Until then blurSupport() is Unknown: the support that was
    // last reported stands, and the effect objects of the old manager stay
    // valid and in use, so blur goes on without a gap.
    if (!binding.manager) {
        notifyChanged(binding);
    }
}

void releaseBackgroundEffect(BackgroundEffectBinding& binding)
{
    release(binding, true);
}

void abandonBackgroundEffect(BackgroundEffectBinding& binding)
{
    // No event of the left connection is read again, but no stale pointer
    // stays in its proxies either.
    if (binding.manager) {
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(binding.manager), nullptr);
    }
    binding.display = nullptr;
    binding.registry = nullptr;
    binding.manager = nullptr;
    binding.managerName = 0;
    binding.capabilities = 0;
    binding.capabilitiesKnown = false;
    binding.advertised.clear();
}

struct ext_background_effect_manager_v1* blurManager(const BackgroundEffectBinding& binding)
{
    if (!binding.manager || !(binding.capabilities & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR)) {
        return nullptr;
    }
    return binding.manager;
}

BlurSupport blurSupport(const BackgroundEffectBinding& binding)
{
    if (!binding.manager) {
        return BlurSupport::Unsupported;
    }
    if (!binding.capabilitiesKnown) {
        return BlurSupport::Unknown;
    }
    return (binding.capabilities & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR) ? BlurSupport::Supported
                                                                                     : BlurSupport::Unsupported;
}

} // namespace PhosphorWayland
