// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// ShaderRegistry's parameter validation / preset / coercion methods, split out
// of shaderregistry.cpp. Same class,
// separate TU, no API change. These use only public helpers (no anonymous-
// namespace member of shaderregistry.cpp), so the split is clean.

#include <PhosphorShaders/ShaderRegistry.h>

#include <PhosphorShaders/CustomParamsKey.h>

#include <QColor>
#include <QLoggingCategory>

namespace PhosphorShaders {

Q_DECLARE_LOGGING_CATEGORY(lcShaderRegistry)

// ═══════════════════════════════════════════════════════════════════════════════
// Parameters, Presets & Validation
// ═══════════════════════════════════════════════════════════════════════════════

QVariantMap ShaderRegistry::presetParams(const QString& shaderId, const QString& presetName) const
{
    const auto pack = m_registry.factory(shaderId);
    if (!pack || !pack->info().isValid()) {
        return {};
    }
    const auto presetIt = pack->info().presets.constFind(presetName);
    if (presetIt == pack->info().presets.constEnd()) {
        return {};
    }
    return validateAndCoerceParams(shaderId, presetIt.value());
}

QStringList ShaderRegistry::shaderPresetNames(const QString& shaderId) const
{
    const auto pack = m_registry.factory(shaderId);
    if (!pack || !pack->info().isValid()) {
        return {};
    }
    return pack->info().presets.keys();
}

QVariantList ShaderRegistry::shaderPresetsVariant(const QString& shaderId) const
{
    const auto pack = m_registry.factory(shaderId);
    if (!pack || !pack->info().isValid()) {
        return {};
    }
    const auto& presets = pack->info().presets;
    QVariantList result;
    result.reserve(presets.size());
    for (auto it = presets.constBegin(); it != presets.constEnd(); ++it) {
        QVariantMap entry;
        entry.insert(QStringLiteral("name"), it.key());
        entry.insert(QStringLiteral("params"), it.value());
        result.append(std::move(entry));
    }
    return result;
}

bool ShaderRegistry::validateParams(const QString& id, const QVariantMap& params) const
{
    const auto pack = m_registry.factory(id);
    if (!pack || !pack->info().isValid()) {
        return false;
    }

    for (const ParameterInfo& param : pack->info().parameters) {
        const auto it = params.constFind(param.id);
        if (it != params.constEnd()) {
            if (!validateParameterValue(param, it.value())) {
                qCWarning(lcShaderRegistry) << "Invalid shader parameter:" << param.id << "for shader:" << id;
                return false;
            }
        }
    }
    return true;
}

bool ShaderRegistry::validateParameterValue(const ParameterInfo& param, const QVariant& value) const
{
    if (param.type == QLatin1String("float")) {
        bool ok = false;
        double v = value.toDouble(&ok);
        if (!ok)
            return false;
        if (param.minValue.isValid() && v < param.minValue.toDouble())
            return false;
        if (param.maxValue.isValid() && v > param.maxValue.toDouble())
            return false;
    } else if (param.type == QLatin1String("int")) {
        bool ok = false;
        int v = value.toInt(&ok);
        if (!ok)
            return false;
        if (param.minValue.isValid() && v < param.minValue.toInt())
            return false;
        if (param.maxValue.isValid() && v > param.maxValue.toInt())
            return false;
    } else if (param.type == QLatin1String("color")) {
        // Metatype-first, matching the surface registry's coercion: a QColor
        // variant stringifies to "" via toString(), so the string-constructor
        // path alone silently failed genuine QColor values.
        if (value.metaType().id() == QMetaType::QColor) {
            if (!value.value<QColor>().isValid())
                return false;
        } else {
            QColor c(value.toString());
            if (!c.isValid())
                return false;
        }
    } else if (param.type == QLatin1String("bool")) {
        // canConvert<bool> is true for nearly every metatype (any QString
        // converts), so restrict to the types that carry a real truth value.
        const int mt = value.metaType().id();
        if (mt != QMetaType::Bool && mt != QMetaType::Int && mt != QMetaType::UInt && mt != QMetaType::LongLong
            && mt != QMetaType::ULongLong && mt != QMetaType::Double)
            return false;
    } else if (param.type == QLatin1String("image")) {
        // An image value is a path (or empty for "no texture"); accept only
        // genuine strings — canConvert<QString> is true for numbers too.
        if (value.metaType().id() != QMetaType::QString)
            return false;
    } else {
        // Unknown type: fail CLOSED.
        //
        // Currently UNREACHABLE on every live path, and deliberately kept as a
        // backstop rather than because a caller needs it today: `type` is a
        // required enum in data/schemas/shader-metadata.schema.json and the schema
        // gate runs before the metadata is parsed, so every value arriving here
        // carries a validated type. In fact all three of `validateParams`,
        // `validateAndCoerceParams` and `presetParams` are currently DEAD: the
        // editor rolls its own preset lookup over the cached variant map
        // (EditorController::presetParams) and returns the values raw, so this
        // validate-and-coerce chain has no live consumer. They are kept as the
        // intended, tested validation surface for a future caller — routing the
        // editor through the registry would revive them (and close the preset
        // image-path validation gap parseShaderMetadata now guards at parse
        // time). The point is that such a caller bypassing the schema gate
        // should hit something here rather than have an unrecognized type
        // waved through.
        return false;
    }
    return true;
}

QVariantMap ShaderRegistry::validateAndCoerceParams(const QString& id, const QVariantMap& params) const
{
    QVariantMap result;
    const auto pack = m_registry.factory(id);
    if (!pack || !pack->info().isValid()) {
        return result;
    }

    for (const ParameterInfo& param : pack->info().parameters) {
        const auto it = params.constFind(param.id);
        if (it != params.constEnd() && validateParameterValue(param, it.value())) {
            result.insert(param.id, it.value());
        } else {
            if (it != params.constEnd()) {
                qCWarning(lcShaderRegistry)
                    << "Shader" << id << "param" << param.id << "failed validation; using default";
            }
            result.insert(param.id, param.defaultValue);
        }
    }
    return result;
}

QVariantMap ShaderRegistry::defaultParams(const QString& id) const
{
    QVariantMap result;
    const auto pack = m_registry.factory(id);
    if (!pack) {
        return result;
    }
    for (const ParameterInfo& param : pack->info().parameters) {
        result.insert(param.id, param.defaultValue);
    }
    return result;
}

} // namespace PhosphorShaders
