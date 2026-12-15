// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorIdentity/VirtualScreenId.h>

#include <QStringView>

namespace PhosphorScreens::Detail {

/// Zero-allocation slice of the physical screen ID prefix before "/vs:".
/// Returns @p screenId unchanged when no virtual-screen suffix is present.
inline QStringView physicalIdView(QStringView screenId) noexcept
{
    const qsizetype sep = screenId.indexOf(PhosphorIdentity::VirtualScreenId::Separator);
    return (sep > 0) ? screenId.left(sep) : screenId;
}

/// True when @p screenId carries a non-empty physical ID before "/vs:".
inline bool isVirtualView(QStringView screenId) noexcept
{
    return screenId.indexOf(PhosphorIdentity::VirtualScreenId::Separator) > 0;
}

} // namespace PhosphorScreens::Detail
