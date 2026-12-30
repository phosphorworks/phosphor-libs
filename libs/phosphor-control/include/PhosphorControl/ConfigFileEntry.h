// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QString>

namespace PhosphorControl {

/// One configuration file registered by an application or control module so
/// the settings shell can list each owner's files and surface read or parse
/// errors.
struct PHOSPHORCONTROL_EXPORT ConfigFileEntry
{
    /// Stable identifier of the owner (for example the module id or app id).
    /// ModuleContext fills this with the module id when left empty and rejects
    /// any other non-empty value.
    QString ownerId{};
    /// Translated display name of the owner. ModuleContext fills this with the
    /// module display name when left empty.
    QString ownerName{};
    /// Absolute path of the configuration file on disk.
    QString filePath{};
    /// Translated error message for this file, or empty when healthy.
    QString error{};
    /// True when this file has an active error. Normalized to true whenever
    /// @c error is non-empty.
    bool hasError = false;
    /// True when the shell may offer an action to open this file externally.
    bool canOpen = true;

    bool operator==(const ConfigFileEntry&) const = default;
};

} // namespace PhosphorControl
