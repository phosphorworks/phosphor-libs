// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorSurfaceQuick/SurfaceShaderItem.h>

#include <QObject>
#include <QtQml/qqmlregistration.h>

namespace PhosphorSurfaceQuick {

/// Registers SurfaceShaderItem in the org.phosphor.surface QML module as a
/// foreign type: the class stays in the shared library, so a program and the
/// QML engine use the same copy of its code and of its meta-object.
struct SurfaceShaderItemForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorSurfaceQuick::SurfaceShaderItem)
    QML_NAMED_ELEMENT(SurfaceShaderItem)
};

} // namespace PhosphorSurfaceQuick
