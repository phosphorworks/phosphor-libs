// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorProtocol/phosphorprotocol_export.h>

namespace PhosphorProtocol {

/// Register every PhosphorProtocol wire type with the Qt D-Bus metatype
/// system. Call once at startup (daemon and compositor plugin) before a value of
/// such a type is sent or read. A bridge that writes the types as JSON uses
/// their metatype names too.
PHOSPHORPROTOCOL_EXPORT void registerWireTypes();

} // namespace PhosphorProtocol
