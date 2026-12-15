// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurface/SurfaceThemeResolve.h>

#include <PhosphorSurface/SurfaceShaderEffect.h>

#include <QString>
#include <QVariant>

#include <optional>

namespace PhosphorSurfaceShaders {

namespace {

/// Linear interpolation between two colors in [0,1] RGB, opaque result. Mirrors
/// Kirigami.ColorUtils.linearInterpolation (PopupFrame's built-in border used it).
QColor lerpColor(const QColor& a, const QColor& b, qreal t)
{
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t, 1.0);
}

QColor variantToColor(const QVariant& value)
{
    if (value.metaType().id() == QMetaType::QColor) {
        return value.value<QColor>();
    }
    if (value.metaType().id() == QMetaType::QString) {
        return QColor(value.toString());
    }
    QColor color = value.value<QColor>();
    if (!color.isValid()) {
        color = QColor(value.toString());
    }
    return color;
}

} // namespace

void resolveThemeParamColors(const SurfaceShaderEffect& effect, QVariantMap& friendlyParams,
                             const SurfaceThemeColors& theme)
{
    static const QString kUseWindowAccent = QStringLiteral("useWindowAccent");
    static const QString kUseThemeNeutral = QStringLiteral("useThemeNeutral");
    static const QString kUseSystemAccent = QStringLiteral("useSystemAccent");
    static const QString kFrameContrast = QStringLiteral("frameContrast");
    static const QString kActiveColor = QStringLiteral("activeColor");
    static const QString kInactiveColor = QStringLiteral("inactiveColor");
    static const QString kUseThemeTint = QStringLiteral("useThemeTint");
    static const QString kShadowColor = QStringLiteral("shadowColor");
    static const QString kGlowColor = QStringLiteral("glowColor");

    // Effective value of a bool param: the caller's override, else the pack's
    // declared default; nullopt when the pack has no such param.
    const auto effectiveFlag = [&](const QString& key) -> std::optional<bool> {
        const SurfaceShaderEffect::ParameterInfo* param = effect.findParameter(key);
        if (!param) {
            return std::nullopt;
        }
        const auto it = friendlyParams.constFind(key);
        return (it != friendlyParams.constEnd()) ? it->toBool() : param->defaultValue.toBool();
    };
    // Effective value of a real-valued param: the caller's override, else the
    // pack's declared default, else @p fallback.
    const auto effectiveReal = [&](const QString& key, double fallback) -> double {
        const SurfaceShaderEffect::ParameterInfo* param = effect.findParameter(key);
        if (!param) {
            return fallback;
        }
        const auto it = friendlyParams.constFind(key);
        return (it != friendlyParams.constEnd()) ? it->toDouble() : param->defaultValue.toDouble();
    };
    // Replace only a declared color's RGB. Its alpha remains the pack/user's
    // intensity, including zero, and an omitted override uses the pack default.
    // @p fallbackAlpha is for a value that does not parse as a color at all:
    // a border color is drawn opaque by every other source, a halo color's
    // alpha is its intensity knob, so each family falls back to its own norm.
    const auto tintDeclaredColor = [&](const QString& key, const QColor& tint, qreal fallbackAlpha) {
        const SurfaceShaderEffect::ParameterInfo* param = effect.findParameter(key);
        if (!param) {
            return;
        }
        const auto it = friendlyParams.constFind(key);
        const QVariant& current = (it != friendlyParams.constEnd()) ? *it : param->defaultValue;
        const QColor color = variantToColor(current);
        QColor resolved = tint;
        resolved.setAlphaF(color.isValid() ? color.alphaF() : fallbackAlpha);
        friendlyParams.insert(key, resolved);
    };
    const bool useWindowAccent = theme.windowAccent.isValid() && effectiveFlag(kUseWindowAccent).value_or(false);

    // Border colors. Window identity takes precedence when requested and
    // available; otherwise a neutral frame-contrast line wins over the system
    // accent.
    //
    // Identity gives activeColor and inactiveColor the SAME identity RGB and
    // keeps each declared color's alpha, so under identity the focus contrast
    // is carried entirely by the alpha pair the pack (or user) declares: a pack
    // that offers useWindowAccent has to declare a translucent inactive color
    // for an unfocused window to read differently. The neutral and system
    // modes write fresh opaque colors instead and are distinguished by hue.
    //
    // The neutral and system modes insert both keys without asking whether the
    // pack declares them (the identity mode reads the declared alpha, so it has
    // to ask): translateSurfaceParams only emits a lane for a declared
    // parameter, so a key written for a pack that lacks it is dropped there.
    if (useWindowAccent) {
        tintDeclaredColor(kActiveColor, theme.windowAccent, 1.0);
        tintDeclaredColor(kInactiveColor, theme.windowAccent, 1.0);
    } else if (effectiveFlag(kUseThemeNeutral).value_or(false)) {
        const QColor neutral =
            lerpColor(theme.background, theme.foreground, qBound(0.0, effectiveReal(kFrameContrast, 0.2), 1.0));
        friendlyParams.insert(kActiveColor, neutral);
        friendlyParams.insert(kInactiveColor, neutral);
    } else if (effectiveFlag(kUseSystemAccent).value_or(false)) {
        QColor accent = theme.accent;
        accent.setAlphaF(1.0);
        QColor inactive = theme.inactive;
        inactive.setAlphaF(1.0);
        friendlyParams.insert(kActiveColor, accent);
        friendlyParams.insert(kInactiveColor, inactive);
    }

    // Halo (glow / shadow) colors, keeping the pack's own color alpha (its
    // intensity knob) in every mode.
    //
    // useThemeTint colors both halos with the theme background so they track
    // light / dark instead of a fixed color. The background is low-chroma, so
    // this reads as a soft theme-matched shadow rather than an additive color
    // smear. When the window identity is in effect the GLOW takes the identity
    // color instead, with or without useThemeTint; the SHADOW never takes it.
    const bool useThemeTint = effectiveFlag(kUseThemeTint).value_or(false);
    if (useThemeTint) {
        tintDeclaredColor(kShadowColor, theme.background, 0.5);
    }
    if (useWindowAccent) {
        tintDeclaredColor(kGlowColor, theme.windowAccent, 0.5);
    } else if (useThemeTint) {
        tintDeclaredColor(kGlowColor, theme.background, 0.5);
    }
}

} // namespace PhosphorSurfaceShaders
