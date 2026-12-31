// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

namespace PhosphorWayland {

/// Put back the QT_WAYLAND_SHELL_INTEGRATION that registerLayerShellPlugin()
/// replaced. Call it only after Qt read the variable. It does nothing when the
/// function did not set the variable, or when another value replaced it.
void restoreShellIntegrationVariable();

} // namespace PhosphorWayland
