// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QObject>

#include <memory>

#include "phosphorshortcuts_export.h"

namespace PhosphorShortcuts {

class IBackend;

/**
 * Backend selection hint for createBackend().
 *
 * Most consumers should pass Auto (the default) and let the library detect
 * the running environment. Explicit hints exist for tests and for consumers
 * that want deterministic behavior in CI.
 */
enum class BackendHint {
    Auto, ///< Detect from the services registered on the D-Bus session bus.
    KGlobalAccel, ///< Force KGlobalAccel. Returns nullptr when the library was
                  ///< built without KF6::GlobalAccel.
    Portal, ///< Force XDG Desktop Portal GlobalShortcuts.
    Native, ///< Reserved for a future native compositor grabber. Currently
            ///< returns nullptr.
};

/**
 * Create a backend instance, or return nullptr when no supported backend is
 * available.
 *
 * Auto-detection order:
 *  1. No D-Bus session bus -> nullptr.
 *  2. `org.kde.kglobalaccel` registered and KF6::GlobalAccel linked ->
 *     KGlobalAccel.
 *  3. `org.freedesktop.portal.Desktop` registered -> Portal.
 *  4. Otherwise -> nullptr.
 *
 * Callers must check the return value for null. Passing a null backend to
 * Registry is a programming error (asserted in debug, logged and dropped in
 * release).
 *
 * The returned backend starts empty with no shortcuts registered. Pass it to
 * a Registry, call bind(), and call flush().
 */
PHOSPHORSHORTCUTS_EXPORT std::unique_ptr<IBackend> createBackend(BackendHint hint = BackendHint::Auto,
                                                                 QObject* parent = nullptr);

} // namespace PhosphorShortcuts
