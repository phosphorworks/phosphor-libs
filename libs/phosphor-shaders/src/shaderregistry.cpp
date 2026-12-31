// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShaders/ShaderRegistry.h>
#include <PhosphorShaders/CustomParamsKey.h>
#include <PhosphorShaders/ShaderParamPreamble.h>
#include "shaderregistry_parse.h"
#include "shaderutils.h"

#include <PhosphorFsLoader/DirectoryLoader.h>
#include <PhosphorFsLoader/PackPathGuard.h>
#include <PhosphorFsLoader/SchemaValidator.h>

#include <QColor>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSet>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <array>

namespace PhosphorShaders {

Q_LOGGING_CATEGORY(lcShaderRegistry, "phosphorshaders.shaderregistry")

// The deterministic shader-id namespace UUID lives with the parser in
// shaderregistry_parse.cpp (its only consumer).

QString ShaderRegistry::ParameterInfo::uniformName() const
{
    if (slot < 0) {
        return QString();
    }

    if (type == QLatin1String("color")) {
        return CustomColors::colorKey(slot);
    }

    if (type == QLatin1String("image")) {
        static_assert(kMaxImageSlots == 4, "Image uniform key table assumes 4 slots");
        if (slot < kMaxImageSlots) {
            static const std::array<QString, kMaxImageSlots> kImageKeys = {
                QStringLiteral("uTexture0"),
                QStringLiteral("uTexture1"),
                QStringLiteral("uTexture2"),
                QStringLiteral("uTexture3"),
            };
            return kImageKeys[static_cast<std::size_t>(slot)];
        }
        return QString();
    }

    return CustomParams::slotKey(slot);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Construction / Destruction
// ═══════════════════════════════════════════════════════════════════════════════

// The metadata parse machinery (resolveWithinPack, parseShaderMetadata,
// shaderMetadataValidator, and ShaderRegistry::parsePackMetadata) moved to
// shaderregistry_parse.cpp — split by concern; this TU keeps the loader
// wiring, the lookup surface, and the uniform translation.
using ShaderRegistryParse::parseShaderMetadata;
using ShaderRegistryParse::resolveWithinPack;
using ShaderRegistryParse::shaderMetadataValidator;

namespace {

/// Strategy parser callback: parse + validate. Returns std::nullopt to
/// skip the shader (missing frag, broken multipass, etc.); the strategy
/// logs the per-file context.
std::optional<ShaderRegistry::ShaderInfo> parseShader(const QString& shaderDir, const QJsonObject& root, bool isUserDir)
{
    // Structural schema gate on metadata.json (identity + parameter contract)
    // before parsing, so a malformed pack is skipped with a clear diagnostic
    // rather than registering a shader with unbindable parameters.
    if (const auto errors = shaderMetadataValidator().validate(root)) {
        qCWarning(lcShaderRegistry) << "Skipping shader pack failing schema validation:" << shaderDir;
        PhosphorFsLoader::logSchemaErrors(lcShaderRegistry(), *errors);
        return std::nullopt;
    }

    ShaderRegistry::ShaderInfo info = parseShaderMetadata(shaderDir, root);
    info.isUserShader = isUserDir;

    // Multipass requires at least one buffer shader; missing → skip.
    if (info.isMultipass && info.bufferShaderPaths.isEmpty()) {
        qCWarning(lcShaderRegistry) << "Skipping multipass shader (missing buffer shader(s)):" << shaderDir;
        return std::nullopt;
    }

    // Fragment shader must exist on disk.
    if (!QFile::exists(info.sourcePath)) {
        qCWarning(lcShaderRegistry) << "Shader missing fragment shader:" << info.sourcePath;
        return std::nullopt;
    }

    // shaderUrl is now set inside parseShaderMetadata (shared with the offline
    // parsePackMetadata path), so no assignment is needed here.

    // Optional preview image. Deliberately excluded from the watch set and
    // the content signature: the preview never feeds the GPU pipeline, so an
    // edited preview.png re-registering (and re-baking) the pack would be
    // pure churn; a stale thumbnail until the next rescan is acceptable.
    QDir dir(shaderDir);
    const QString previewPath = dir.filePath(QStringLiteral("preview.png"));
    if (QFile::exists(previewPath)) {
        info.previewPath = previewPath;
    }

    return info;
}

/// Per-payload watch list — the shader subdir's `*.frag/*.vert/*.glsl/*.json`
/// files. The strategy already adds the metadata.json itself, so we skip
/// it here to avoid a duplicate watch entry; everything else (auxiliary
/// presets / settings JSON, additional GLSL includes, the frag/vert
/// pair, the buffer-pass shaders for multipass) is added so atomic-
/// rename saves on any of them re-fire the rescan.
QStringList shaderEntryWatchPaths(const ShaderRegistry::ShaderInfo& info)
{
    // The pack root, not the frag's directory — a custom `fragmentShader`
    // may sit in a pack subdirectory, and the watch glob must cover the
    // directory metadata.json lives in. Fallback for hand-built ShaderInfo
    // (tests) that set only sourcePath.
    QDir dir(info.packDir.isEmpty() ? QFileInfo(info.sourcePath).absolutePath() : info.packDir);
    const QStringList shaderFiles = dir.entryList(
        {QStringLiteral("*.frag"), QStringLiteral("*.vert"), QStringLiteral("*.glsl"), QStringLiteral("*.json")},
        QDir::Files);
    QStringList paths;
    paths.reserve(shaderFiles.size());
    for (const QString& f : shaderFiles) {
        if (f == QLatin1String("metadata.json")) {
            // Already covered by the strategy's per-entry add — skipping
            // here keeps the watch set minimal and the per-file
            // diagnostics clean (the base dedups silently, but emitting
            // both wastes the dedup pass).
            continue;
        }
        paths.append(dir.filePath(f));
    }
    // The pack-root glob above is non-recursive, so a pack whose frag/vert/
    // buffer sits in a SUBDIRECTORY (the very shape the packDir field exists to
    // support) would not be watched and would silently miss live-reload.
    // Append the resolved compiled paths explicitly — they are absolute and the
    // loader dedups against the glob entries — mirroring the surface registry's
    // effectWatchPaths.
    const auto appendIfNew = [&paths](const QString& p) {
        if (!p.isEmpty() && !paths.contains(p)) {
            paths.append(p);
        }
    };
    appendIfNew(info.sourcePath);
    appendIfNew(info.vertexShaderPath);
    for (const QString& buf : info.bufferShaderPaths) {
        appendIfNew(buf);
    }
    return paths;
}

QStringList shaderTopLevelWatchPaths(const QString& searchPath)
{
    QStringList paths;
    QDir dir(searchPath);
    if (!dir.exists()) {
        return paths;
    }
    const QStringList nameFilters = {QStringLiteral("*.frag"), QStringLiteral("*.vert"), QStringLiteral("*.glsl"),
                                     QStringLiteral("*.json")};
    const QStringList topFiles = dir.entryList(nameFilters, QDir::Files);
    for (const QString& f : topFiles) {
        paths.append(dir.filePath(f));
    }
    QDir sharedDir(searchPath + QStringLiteral("/shared"));
    if (sharedDir.exists()) {
        const QStringList sharedFiles = sharedDir.entryList(nameFilters, QDir::Files);
        for (const QString& f : sharedFiles) {
            paths.append(sharedDir.filePath(f));
        }
    }
    return paths;
}

bool shaderSubdirSkip(const QString& subdirName)
{
    return subdirName == QLatin1String("none") || subdirName == QLatin1String("shared");
}

// Per-entry content signature: the path|size|mtime of every file that
// defines a pack — its metadata.json plus frag/vert/buffer shaders. Drives
// MetadataPackLoader's per-entry reconcile so an edit to a pack's metadata
// OR its shader sources re-registers THAT pack (fresh ShaderInfo) while
// leaving unedited siblings untouched. Edits to SHARED includes
// (common.glsl, audio.glsl, the default zone.vert) belong to no single
// pack — they reach the loader's coarse onCommitted hook via the
// per-directory watch set (shaderTopLevelWatchPaths) and re-emit
// shadersChanged without per-pack churn.
void shaderContentSignature(QCryptographicHash& hasher, const ShaderRegistry::ShaderInfo& info)
{
    const auto mixFile = [&hasher](const QString& path) {
        if (path.isEmpty()) {
            return;
        }
        const QFileInfo fi(path);
        hasher.addData(path.toUtf8());
        if (fi.exists()) {
            hasher.addData(QByteArray::number(fi.size()));
            hasher.addData(QByteArray::number(fi.lastModified().toMSecsSinceEpoch()));
        } else {
            // Stable sentinel for absent files: lastModified() on an invalid
            // datetime is implementation-defined (same contract as
            // MetadataPackScanStrategy's watch-set hash).
            hasher.addData(QByteArrayView("missing"));
        }
    };
    // metadata.json lives at the pack root, which is NOT necessarily the
    // frag's directory (a custom `fragmentShader` may sit in a subdirectory).
    const QString metaBase = !info.packDir.isEmpty() ? info.packDir
        : !info.sourcePath.isEmpty()                 ? QFileInfo(info.sourcePath).absolutePath()
                                                     : QString();
    if (!metaBase.isEmpty()) {
        mixFile(metaBase + QStringLiteral("/metadata.json"));
    }
    mixFile(info.sourcePath);
    mixFile(info.vertexShaderPath);
    for (const QString& buf : info.bufferShaderPaths) {
        mixFile(buf);
    }
    // isUser is set from the user-path classification, NOT from file content —
    // it can flip (setUserPath after addSearchPaths) with no file change, so
    // mix it in or the reconcile would keep the stale-classification entry.
    hasher.addData(info.isUserShader ? "u" : "s");
}

} // namespace

ShaderRegistry::ShaderRegistry(QObject* parent)
    : QObject(parent)
    , m_loader(std::make_unique<PhosphorRegistry::MetadataPackLoader<ShaderPack>>(
          &m_registry,
          // Parser: reuse the existing metadata→ShaderInfo parse, then wrap
          // the result in a ShaderPack for the registry.
          [](const QString& subdir, const QJsonObject& root, bool isUser) -> std::shared_ptr<ShaderPack> {
              std::optional<ShaderInfo> info = parseShader(subdir, root, isUser);
              return info ? std::make_shared<ShaderPack>(std::move(*info)) : nullptr;
          },
          lcShaderRegistry()))
{
    // Watch each pack's frag/vert/buffer sources (per-entry) + the shared
    // top-level includes (per-directory); skip the "none"/"shared" sentinel
    // subdirs. The per-entry content signature drives the reconcile so a
    // metadata- or source-edited pack re-registers with fresh info; the
    // coarse onCommitted hook re-emits shadersChanged on any committed
    // rescan (incl. shared-include edits), matching the legacy registry's
    // single shadersChanged-on-any-change contract.
    m_loader->setPerEntryWatchPaths([](const ShaderPack& p) {
        return shaderEntryWatchPaths(p.info());
    });
    m_loader->setPerDirectoryWatchPaths(shaderTopLevelWatchPaths);
    m_loader->setPerSubdirSkip(shaderSubdirSkip);
    m_loader->setSignatureContrib([](QCryptographicHash& hasher, const ShaderPack& p) {
        shaderContentSignature(hasher, p.info());
    });
    // Q_EMIT through `this`: a most-derived ctor (an app's ShaderRegistry)
    // may call addSearchPaths from its own body, firing this while still on
    // the stack — harmless, nothing has connected yet.
    m_loader->setOnCommitted([this]() {
        Q_EMIT shadersChanged();
    });
}

ShaderRegistry::~ShaderRegistry() = default;

// ── Search paths (forwarded to the loader) ───────────────────────────────

void ShaderRegistry::addSearchPath(const QString& path, PhosphorFsLoader::LiveReload liveReload)
{
    m_loader->addSearchPath(path, liveReload);
}

void ShaderRegistry::addSearchPaths(const QStringList& paths, PhosphorFsLoader::LiveReload liveReload,
                                    PhosphorFsLoader::RegistrationOrder order)
{
    m_loader->addSearchPaths(paths, liveReload, order);
}

QStringList ShaderRegistry::searchPaths() const
{
    return m_loader->searchPaths();
}

void ShaderRegistry::setUserPath(const QString& path)
{
    m_loader->setUserPath(path);
}

void ShaderRegistry::refresh()
{
    m_loader->refresh();
}

// ═══════════════════════════════════════════════════════════════════════════════
// Shader Identity Helpers
// ═══════════════════════════════════════════════════════════════════════════════

QString ShaderRegistry::noneShaderUuid()
{
    // Empty string means "no shader" — keeps things simple
    return QString();
}

bool ShaderRegistry::isNoneShader(const QString& id)
{
    return id.isEmpty();
}

// ═══════════════════════════════════════════════════════════════════════════════
// Shader Discovery & Loading
// ═══════════════════════════════════════════════════════════════════════════════

void ShaderRegistry::reportShaderBakeStarted(const QString& shaderId)
{
    Q_EMIT shaderCompilationStarted(shaderId);
}

void ShaderRegistry::reportShaderBakeFinished(const QString& shaderId, bool success, const QString& error)
{
    Q_EMIT shaderCompilationFinished(shaderId, success, error);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Query Methods
// ═══════════════════════════════════════════════════════════════════════════════

QList<ShaderRegistry::ShaderInfo> ShaderRegistry::availableShaders() const
{
    // Registry iteration is insertion order; sort by id for deterministic
    // output across rescans (the ids are UUIDv5 strings, so the order is
    // stable but not humanly alphabetical; the legacy strategy returned
    // sorted too).
    QList<ShaderInfo> result;
    result.reserve(m_registry.size());
    m_registry.forEach([&result](const std::shared_ptr<ShaderPack>& pack) {
        result.append(pack->info());
    });
    std::sort(result.begin(), result.end(), [](const ShaderInfo& a, const ShaderInfo& b) {
        return a.id < b.id;
    });
    return result;
}

QVariantList ShaderRegistry::availableShadersVariant() const
{
    const QList<ShaderInfo> sorted = availableShaders();
    QVariantList result;
    result.reserve(sorted.size());
    for (const ShaderInfo& info : sorted) {
        result.append(shaderInfoToVariantMap(info));
    }
    return result;
}

ShaderRegistry::ShaderInfo ShaderRegistry::shader(const QString& id) const
{
    const auto pack = m_registry.factory(id);
    return pack ? pack->info() : ShaderInfo{};
}

QVariantMap ShaderRegistry::shaderInfo(const QString& id) const
{
    const auto pack = m_registry.factory(id);
    if (!pack) {
        return QVariantMap();
    }
    return shaderInfoToVariantMap(pack->info());
}

QUrl ShaderRegistry::shaderUrl(const QString& id) const
{
    if (isNoneShader(id)) {
        return QUrl();
    }
    const auto pack = m_registry.factory(id);
    return pack ? pack->info().shaderUrl : QUrl();
}

// ═══════════════════════════════════════════════════════════════════════════════
// Variant Map Conversion (merged from params.cpp)
// ═══════════════════════════════════════════════════════════════════════════════

QVariantMap ShaderRegistry::shaderInfoToVariantMap(const ShaderInfo& info) const
{
    QVariantMap map;
    // Required fields (always set to non-empty strings)
    map[QStringLiteral("id")] = info.id.isEmpty() ? QStringLiteral("unknown") : info.id;
    map[QStringLiteral("name")] = info.name.isEmpty() ? info.id : info.name;
    map[QStringLiteral("description")] = info.description; // Empty string is OK
    map[QStringLiteral("author")] = info.author;
    map[QStringLiteral("version")] = info.version;
    map[QStringLiteral("isUserShader")] = info.isUserShader;
    map[QStringLiteral("category")] = info.category;
    map[QStringLiteral("isValid")] = info.isValid();

    // Optional fields - only include if non-empty
    if (info.shaderUrl.isValid()) {
        map[QStringLiteral("shaderUrl")] = info.shaderUrl.toString();
    } else {
        map[QStringLiteral("shaderUrl")] = QString(); // Empty string, not null
    }

    if (!info.previewPath.isEmpty()) {
        map[QStringLiteral("previewPath")] = info.previewPath;
    } else {
        map[QStringLiteral("previewPath")] = QString(); // Empty string, not null
    }

    // Multipass shader metadata
    map[QStringLiteral("multipass")] = info.isMultipass;
    map[QStringLiteral("bufferShaderPaths")] = info.bufferShaderPaths;
    map[QStringLiteral("bufferFeedback")] = info.bufferFeedback;
    map[QStringLiteral("bufferScale")] = info.bufferScale;
    map[QStringLiteral("halfFloatBuffers")] = info.halfFloatBuffers;
    map[QStringLiteral("bufferWrap")] = info.bufferWrap;
    if (!info.bufferWraps.isEmpty()) {
        map[QStringLiteral("bufferWraps")] = QVariant::fromValue(info.bufferWraps);
    }
    map[QStringLiteral("bufferFilter")] = info.bufferFilter;
    if (!info.bufferFilters.isEmpty()) {
        map[QStringLiteral("bufferFilters")] = QVariant::fromValue(info.bufferFilters);
    }
    // Keys match metadata.json names ("wallpaper", "depthBuffer"), not Q_PROPERTY names
    map[QStringLiteral("wallpaper")] = info.useWallpaper;
    map[QStringLiteral("depthBuffer")] = info.useDepthBuffer;

    // Parameters list (empty list is OK)
    QVariantList params;
    for (const ParameterInfo& param : info.parameters) {
        params.append(parameterInfoToVariantMap(param));
    }
    map[QStringLiteral("parameters")] = params;

    // Presets list
    QVariantList presetsList;
    for (auto it = info.presets.constBegin(); it != info.presets.constEnd(); ++it) {
        QVariantMap presetMap;
        presetMap[QStringLiteral("name")] = it.key();
        presetMap[QStringLiteral("params")] = it.value();
        presetsList.append(presetMap);
    }
    map[QStringLiteral("presets")] = presetsList;

    return map;
}

QVariantMap ShaderRegistry::parameterInfoToVariantMap(const ParameterInfo& param) const
{
    QVariantMap map;
    map[QStringLiteral("id")] = param.id;
    map[QStringLiteral("name")] = param.name;
    map[QStringLiteral("type")] = param.type;
    map[QStringLiteral("slot")] = param.slot;
    map[QStringLiteral("mapsTo")] = param.uniformName(); // Computed from slot for compatibility
    map[QStringLiteral("useZoneColor")] = param.useZoneColor;
    if (!param.wrap.isEmpty()) {
        map[QStringLiteral("wrap")] = param.wrap;
    }
    // Carried into the map because the preview hosts scale px-denominated
    // parameters by how much they shrink the surface, and they reach the
    // parameter list through exactly this map (ShaderPreviewController's
    // backend hands them shaderInfo()).
    if (!param.unit.isEmpty()) {
        map[QStringLiteral("unit")] = param.unit;
    }

    // Only include optional values if they are valid
    if (!param.group.isEmpty()) {
        map[QStringLiteral("group")] = param.group;
    }
    if (param.defaultValue.isValid()) {
        map[QStringLiteral("default")] = param.defaultValue;
    }
    if (param.minValue.isValid()) {
        map[QStringLiteral("min")] = param.minValue;
    }
    if (param.maxValue.isValid()) {
        map[QStringLiteral("max")] = param.maxValue;
    }
    if (!param.options.isEmpty()) {
        map[QStringLiteral("options")] = param.options;
    }

    return map;
}

// ═══════════════════════════════════════════════════════════════════════════════
// Uniform Translation
// ═══════════════════════════════════════════════════════════════════════════════

QVariantMap ShaderRegistry::translateParamsToUniforms(const QString& shaderId, const QVariantMap& storedParams) const
{
    QVariantMap result;
    if (isNoneShader(shaderId)) {
        return result;
    }
    const auto pack = m_registry.factory(shaderId);
    if (!pack || !pack->info().isValid()) {
        return result;
    }
    const ShaderInfo& info = pack->info();

    // Build translation map from parameter definitions
    // Also start with default values for uniforms that aren't in storedParams
    for (const ParameterInfo& param : info.parameters) {
        const QString uName = param.uniformName();
        if (uName.isEmpty()) {
            continue; // Parameter doesn't map to a uniform
        }

        const auto storedIt = storedParams.constFind(param.id);
        const bool fromUser = (storedIt != storedParams.constEnd());
        const bool isColor = (param.type == QLatin1String("color"));
        const bool isImage = (!isColor && param.type == QLatin1String("image"));

        QVariant translatedVal;
        if (fromUser) {
            const QVariant& value = storedIt.value();

            // Handle color type - keep as QString for marshalling compatibility
            if (isColor && value.typeId() == QMetaType::QString) {
                const QColor color(value.toString());
                if (color.isValid()) {
                    translatedVal = color.name(QColor::HexArgb);
                } else {
                    const QColor defColor(param.defaultValue.toString());
                    translatedVal = defColor.isValid() ? defColor.name(QColor::HexArgb) : QStringLiteral("#00000000");
                }
            } else {
                translatedVal = value;
            }
        } else {
            // Use default value for missing parameters
            if (isColor) {
                const QColor color(param.defaultValue.toString());
                translatedVal = color.isValid() ? color.name(QColor::HexArgb) : QStringLiteral("#00000000");
            } else if (!param.defaultValue.isValid() || param.defaultValue.isNull()) {
                if (isImage) {
                    translatedVal = QString();
                } else if (param.type == QLatin1String("bool")) {
                    translatedVal = false;
                } else {
                    translatedVal = 0.0;
                }
            } else {
                translatedVal = param.defaultValue;
            }
        }

        if (isImage) {
            QString imgPath = translatedVal.toString();
            if (!imgPath.isEmpty()) {
                const QDir shaderDir =
                    info.packDir.isEmpty() ? QFileInfo(info.sourcePath).absoluteDir() : QDir(info.packDir);
                imgPath = resolveWithinPack(shaderDir, imgPath,
                                            fromUser ? PhosphorFsLoader::AbsolutePathPolicy::Trust
                                                     : PhosphorFsLoader::AbsolutePathPolicy::Reject);
            }
            result.insert(uName, imgPath);
            if (!imgPath.isEmpty()) {
                QString wrap = param.wrap;
                if (!wrap.isEmpty() && !isValidWrapToken(wrap)) {
                    qCWarning(lcShaderRegistry) << "Shader" << info.id << "param" << param.id
                                                << "declares unknown wrap mode" << wrap << "- using clamp";
                    wrap.clear();
                }
                result.insert(uName + QStringLiteral("_wrap"), wrap.isEmpty() ? QStringLiteral("clamp") : wrap);

                const QString svgSizeKey = param.id + QStringLiteral("_svgSize");
                const auto svgIt = storedParams.constFind(svgSizeKey);
                if (svgIt != storedParams.constEnd()) {
                    result.insert(uName + QStringLiteral("_svgSize"), svgIt.value());
                }
            }
        } else {
            result.insert(uName, translatedVal);
        }
    }

    return result;
}

QString ShaderRegistry::paramPreamble(const ShaderInfo& info)
{
    // By the time this runs, parseShaderMetadata has resolved every VALID-id
    // parameter's slot to >= 0 — an explicit metadata `slot`, or one auto-assigned
    // by declaration order when omitted (most migrated packs drop `slot`); an
    // invalid-id param keeps slot -1 and is skipped identically by buildParamPreamble
    // (no define) and translateParamsToUniforms (no upload). So each emitted
    // PreambleParam carries a concrete explicit slot (buildParamPreamble's
    // auto-numbering isn't exercised on this zone path). buildParamPreamble turns
    // each into `#define p_<id> <glsl-accessor>` using the same slot→accessor rule
    // ParameterInfo::uniformName()/translateParamsToUniforms upload to: color →
    // customColors[slot], image → uTexture<slot>, else → customParams[slot/4].
    // <xyzw>. So p_<id> reads exactly the lane the value lands in.
    QList<PreambleParam> params;
    params.reserve(info.parameters.size());
    for (const ParameterInfo& p : info.parameters) {
        PreambleParam entry;
        entry.id = p.id;
        if (p.type == QLatin1String("color")) {
            entry.pool = PreambleParam::Pool::Color;
        } else if (p.type == QLatin1String("image")) {
            entry.pool = PreambleParam::Pool::Image;
        } else {
            entry.pool = PreambleParam::Pool::Scalar;
        }
        entry.explicitSlot = p.slot;
        params.append(entry);
    }
    return buildParamPreamble(params);
}

// ShaderRegistry::parsePackMetadata is implemented in shaderregistry_parse.cpp
// alongside the shared parser it delegates to.

} // namespace PhosphorShaders
