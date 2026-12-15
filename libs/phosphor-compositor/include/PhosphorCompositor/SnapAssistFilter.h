// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/IHost.h>
#include <PhosphorIdentity/WindowId.h>
#include <PhosphorProtocol/ZoneTypes.h>

#include <QSet>
#include <QString>

#include <functional>

namespace PhosphorCompositor {

/**
 * @brief Compositor-agnostic snap assist candidate builder.
 *
 * Filters windows through IHost snapshots to build the candidate list
 * for the snap assist overlay.
 */
namespace SnapAssistFilter {

/**
 * @brief Build snap assist candidates from an IHost using flat WindowSnapshots.
 *
 * Filters out minimized windows, windows outside the active desktop or
 * activity, and windows rejected by @p windowFilter. Also skips
 * @p excludeWindowId, snapped windows, and windows on other physical monitors.
 *
 * @param host              Compositor host for window snapshots.
 * @param excludeWindowId   Window to exclude (the one that was just snapped).
 * @param screenId          Only include windows on the same physical monitor as
 *                          this ID (empty includes all). Matched with
 *                          @c PhosphorIdentity::VirtualScreenId::samePhysical.
 * @param snappedWindowIds  Set of window IDs that are already snapped.
 * @param windowFilter      Optional host-specific window eligibility predicate.
 * @return Typed list of candidates (windowId, icon, caption). Leaves
 *         compositorHandle empty for the host to populate.
 */
PHOSPHORCOMPOSITOR_EXPORT PhosphorProtocol::SnapAssistCandidateList
buildCandidates(const IHost* host, const QString& excludeWindowId, const QString& screenId,
                const QSet<QString>& snappedWindowIds,
                const std::function<bool(const WindowSnapshot&)>& windowFilter = {});

} // namespace SnapAssistFilter
} // namespace PhosphorCompositor
