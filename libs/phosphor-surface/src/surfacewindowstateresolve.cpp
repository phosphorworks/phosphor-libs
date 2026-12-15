// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurface/SurfaceWindowStateResolve.h>

#include <PhosphorSurface/SurfaceShaderEffect.h>

#include <QString>
#include <QVariant>

namespace PhosphorSurfaceShaders {

bool resolveWindowStateParams(const SurfaceShaderEffect& effect, QVariantMap& friendlyParams, bool maximized,
                              bool squareCorners)
{
    if (!maximized) {
        return true;
    }
    // A declared flag only: a value in the map for a flag the pack never
    // declared is not the pack's opinion and must not drop it from the chain.
    static const QString kHideKey = QStringLiteral("hideWhenMaximized");
    if (const SurfaceShaderEffect::ParameterInfo* hide = effect.findParameter(kHideKey)) {
        const auto it = friendlyParams.constFind(kHideKey);
        const bool hidden = (it != friendlyParams.constEnd()) ? it->toBool() : hide->defaultValue.toBool();
        if (hidden) {
            return false;
        }
    }
    static const QString kRadiusKey = QStringLiteral("cornerRadius");
    if (squareCorners && effect.findParameter(kRadiusKey)) {
        friendlyParams.insert(kRadiusKey, 0);
    }
    return true;
}

} // namespace PhosphorSurfaceShaders
