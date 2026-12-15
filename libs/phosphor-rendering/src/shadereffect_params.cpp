// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRendering/ShaderEffect.h>
#include <PhosphorRendering/ShaderNodeRhi.h>

#include "internal.h"

#include <PhosphorShaders/CustomParamsKey.h>

#include <QJSValue>
#include <QMutexLocker>
#include <QStringView>
#include <QVariant>

#include <bit>
#include <cmath>
#include <cstdint>

namespace PhosphorRendering {

// Keep the slot-array sizes in lock-step with the key producer's budgets. The
// loops below index `m_customParams` / `m_customColors` by the slot number the
// key encodes, so a drift between the two would either drop the tail slots the
// producer can emit or read past what the arrays hold. Same form and reason as
// the kMaxUserTextureSlots assert in shadereffect.cpp.
static_assert(kMaxCustomParams == PhosphorShaders::CustomParams::kVecCount,
              "PhosphorRendering::kMaxCustomParams must equal PhosphorShaders::CustomParams::kVecCount");
static_assert(kMaxCustomColors == PhosphorShaders::CustomColors::kColorCount,
              "PhosphorRendering::kMaxCustomColors must equal PhosphorShaders::CustomColors::kColorCount");

QVariant peelQmlVariant(const QVariant& value)
{
    // Bounded loop, not `while (true)`: a wrapper chain this deep is already
    // pathological, and an unbounded peel would hang on a self-referencing
    // one. Five iterations is the previous maximum peel depth (one QJSValue
    // step ahead of a four-deep QVariant loop) preserved exactly, with the
    // QJSValue check moved INSIDE the loop so a chain that terminates in a
    // QJSValue — rather than starting with one — is peeled too.
    QVariant unwrapped = value;
    for (int depth = 0; depth < 5; ++depth) {
        const int id = unwrapped.metaType().id();
        if (id == qMetaTypeId<QJSValue>()) {
            unwrapped = unwrapped.value<QJSValue>().toVariant();
        } else if (id == QMetaType::QVariant) {
            unwrapped = unwrapped.value<QVariant>();
        } else {
            break;
        }
    }
    return unwrapped;
}

// ============================================================================
// Single-pass key decoder helpers for setShaderParams and audio clamping
// ============================================================================
namespace {

static_assert(kMaxCustomParams == 8, "Single-digit customParams<1..8>_<x|y|z|w> decoder assumes 8 slots");
static_assert(kMaxCustomColors == 16, "customColor<1..16> decoder assumes 16 slots");
static_assert(kMaxUserTextureSlots == 4, "Single-digit uTexture<0..3> decoder assumes 4 slots");

constexpr float clampAudioSample(float v) noexcept
{
    if (!(v >= 0.0f)) {
        return 0.0f;
    }
    return v <= 1.0f ? v : 1.0f;
}

QColor extractValidColor(const QVariant& val, const QColor& defaultVal)
{
    // QString FIRST, not last. QtGui registers a QString->QColor converter, so
    // canConvert<QColor>() answers true for every string. Parsing QString here
    // rejects invalid names ("", "notacolor") and keeps the prior color.
    if (val.typeId() == QMetaType::QString) {
        const QColor color(val.toString());
        return color.isValid() ? color : defaultVal;
    }
    if (val.canConvert<QColor>()) {
        const QColor color = val.value<QColor>();
        if (color.isValid()) {
            return color;
        }
    }
    return defaultVal;
}

} // namespace

// ============================================================================
// SVG rasterization safety caps
// ============================================================================
//
// The per-axis ceiling (`kMaxSvgDimension`) and byte budget
// (`kMaxSvgPixelBytes`) are public `static constexpr` members on
// `ShaderEffect` so consumers (UI sliders, validators, tests) can mirror the
// clamp without hardcoding the value. See ShaderEffect.h for the contract.

// ============================================================================
// Shader Parameters / Buffer Setters
// ============================================================================

void ShaderEffect::setShaderParams(const QVariantMap& params)
{
    // Normal fast path: byte-equal params map means there's nothing to
    // re-parse and no GPU-visible state to mutate. ONE exception:
    // `setUserTexture` may have intervened since the last params push,
    // clearing the per-slot path cache and storing a QImage directly.
    // In that case the unchanged `uTextureN` entry in `params` must be
    // honored (re-loaded from disk) so the path-driven contract wins
    // back over the direct push. We bypass the early-return exactly
    // once per intervening direct push; the flag is cleared at the end
    // of the parse branch below.
    if (m_shaderParams == params && !m_userTexturesDirectlyOverridden) {
        return;
    }
    // Always update the stored map BEFORE the per-key parsing below — the
    // next call's equality short-circuit depends on this cache being
    // current, even when the only differences between the previous and
    // incoming map are irrelevant keys (no customParams / customColor /
    // uTexture* / *_wrap / *_svgSize entries). Without an unconditional
    // cache update, an irrelevant-key churn (e.g. a sibling QML binding
    // that round-trips an unrelated metadata field through the params
    // map) would re-enter the full parse on every call because the
    // equality check stayed false forever.
    //
    // Whether the stored map actually changed is tracked separately: the
    // `shaderParams` Q_PROPERTY reads this member, so anything bound to it
    // goes stale if a push that differs only in keys this decoder ignores
    // updates the member without notifying. Property notification and
    // scene-graph invalidation are separate concerns — the notify follows the
    // member, `update()` follows `anyMutation` below.
    const bool storedParamsChanged = (m_shaderParams != params);
    m_shaderParams = params;

    // Per-call mutation tracker. The stored-map update above keeps the
    // equality check honest, but `update()` should only fire when this
    // call actually changed a
    // uniform / texture / color slot the GPU consumes — payloads that
    // differ only in irrelevant keys carry no rendering-visible change
    // and should not invalidate the scene graph. Each branch below that
    // mutates a member sets `anyMutation = true`; the trailing `update()`
    // checks the flag.
    bool anyMutation = false;

    // Parse the canonical slot-keyed entries that both registries
    // (`PhosphorShaders::ShaderRegistry::translateParamsToUniforms` for
    // overlay shaders, `PhosphorAnimationShaders::AnimationShaderRegistry::
    // translateAnimationParams` for animation shaders) emit:
    //   • `customParams1_x` … `customParams8_w` → `m_customParams[0..7]`
    //   • `customColor1`     … `customColor16`  → `m_customColors[0..15]`
    //
    // Slot-key format comes from `PhosphorShaders::CustomParams::slotKey`
    // — the cross-library canonical helper alongside `BaseUniforms`.
    //
    // Until this lived in the base class, only `ZoneShaderItem` (overlay)
    // performed the parse — animation shaders driven by bare `ShaderEffect`
    // (e.g. `SurfaceAnimator::runLeg` for daemon overlay-surface
    // transitions) silently dropped every declared parameter. Now any
    // consumer that calls `setShaderParams` with translated keys lands the
    // values in the UBO via `setCustomParamAt` / `setCustomColorAt`.
    //
    // Pin a local CoW copy of `params` with one refcount bump and zero heap
    // allocation. This keeps cached `const QVariant*` pointers valid if a
    // connected slot mutates the caller's map and re-enters `setShaderParams()`.
    const QVariantMap pinnedParams = params;

    // Single-pass zero-allocation key decode over `pinnedParams`. Classifies
    // canonical keys (`customParams<1..8>_<x|y|z|w>`, `customColor<1..16>`,
    // `uTexture<0..3>`, `uTexture<0..3>_wrap`, `uTexture<0..3>_svgSize`)
    // directly without constructing temporary QStrings or performing per-slot
    // map lookups, then commits mutations in ascending slot order.
    std::array<float, kMaxCustomParams * 4> stagedFloats = {};
    uint32_t touchedLaneMask = 0;
    std::array<const QVariant*, kMaxCustomColors> colorVars = {};
    uint16_t colorMask = 0;
    std::array<const QVariant*, kMaxUserTextures> texPathVars = {};
    std::array<const QVariant*, kMaxUserTextures> texWrapVars = {};
    std::array<const QVariant*, kMaxUserTextures> texSvgSizeVars = {};
    uint8_t texMask = 0;

    for (auto it = pinnedParams.constBegin(); it != pinnedParams.constEnd(); ++it) {
        const QString& key = it.key();
        const qsizetype len = key.size();
        if (len < 9) {
            continue;
        }
        const char16_t first = key.at(0).unicode();
        if (first == u'c') {
            if (len == 15 && key.startsWith(QLatin1String("customParams"))) {
                const char16_t slotCh = key.at(12).unicode();
                if (slotCh >= u'1' && slotCh <= u'8' && key.at(13) == u'_') {
                    const int vec = static_cast<int>(slotCh - u'1');
                    int comp = -1;
                    switch (key.at(14).unicode()) {
                    case u'x':
                        comp = 0;
                        break;
                    case u'y':
                        comp = 1;
                        break;
                    case u'z':
                        comp = 2;
                        break;
                    case u'w':
                        comp = 3;
                        break;
                    default:
                        break;
                    }
                    if (comp >= 0) {
                        bool ok = false;
                        const float val = it.value().toFloat(&ok);
                        if (ok) {
                            const int lane = vec * 4 + comp;
                            stagedFloats[static_cast<std::size_t>(lane)] = val;
                            touchedLaneMask |= (uint32_t{1} << static_cast<unsigned>(lane));
                        }
                    }
                }
            } else if ((len == 12 || len == 13) && key.startsWith(QLatin1String("customColor"))) {
                int slot = -1;
                if (len == 12) {
                    const char16_t c0 = key.at(11).unicode();
                    if (c0 >= u'1' && c0 <= u'9') {
                        slot = static_cast<int>(c0 - u'1');
                    }
                } else {
                    const char16_t c0 = key.at(11).unicode();
                    const char16_t c1 = key.at(12).unicode();
                    if (c0 == u'1' && c1 >= u'0' && c1 <= u'6') {
                        slot = 9 + static_cast<int>(c1 - u'0');
                    }
                }
                if (slot >= 0) {
                    colorVars[static_cast<std::size_t>(slot)] = &it.value();
                    colorMask |= static_cast<uint16_t>(1U << slot);
                }
            }
        } else if (first == u'u' && key.startsWith(QLatin1String("uTexture"))) {
            const char16_t slotCh = key.at(8).unicode();
            if (slotCh >= u'0' && slotCh <= u'3') {
                const int slot = static_cast<int>(slotCh - u'0');
                const std::size_t idx = static_cast<std::size_t>(slot);
                if (len == 9) {
                    texPathVars[idx] = &it.value();
                    texMask |= static_cast<uint8_t>(1U << slot);
                } else if (len == 14 && QStringView(key).sliced(9) == u"_wrap") {
                    texWrapVars[idx] = &it.value();
                    texMask |= static_cast<uint8_t>(1U << slot);
                } else if (len == 17 && QStringView(key).sliced(9) == u"_svgSize") {
                    texSvgSizeVars[idx] = &it.value();
                    texMask |= static_cast<uint8_t>(1U << slot);
                }
            }
        }
    }

    for (int i = 0; i < kMaxCustomParams; ++i) {
        const uint32_t vecMask = (touchedLaneMask >> static_cast<unsigned>(i * 4)) & 0xFU;
        if (vecMask == 0U) {
            continue;
        }
        // Read live m_customParams[i] at commit time so untouched lanes keep
        // any edits made by slots connected to earlier customParamsChanged()
        // emissions.
        const QVector4D before = m_customParams[static_cast<std::size_t>(i)];
        QVector4D next = before;
        const std::size_t base = static_cast<std::size_t>(i * 4);
        if ((vecMask & 1U) != 0U) {
            next.setX(stagedFloats[base]);
        }
        if ((vecMask & 2U) != 0U) {
            next.setY(stagedFloats[base + 1]);
        }
        if ((vecMask & 4U) != 0U) {
            next.setZ(stagedFloats[base + 2]);
        }
        if ((vecMask & 8U) != 0U) {
            next.setW(stagedFloats[base + 3]);
        }
        if (next != before) {
            setCustomParamAt(i, next);
            anyMutation = true;
        }
    }

    for (uint16_t mask = colorMask; mask != 0U;) {
        const int i = std::countr_zero(mask);
        mask &= static_cast<uint16_t>(mask - 1U);
        const QColor before = customColorAt(i);
        const QColor next = extractValidColor(*colorVars[static_cast<std::size_t>(i)], before);
        if (next != before) {
            setCustomColorAt(i, next);
            anyMutation = true;
        }
    }

    // ── User textures (uTexture0..3, uTexture0_wrap, uTexture0_svgSize) ──
    for (uint8_t mask = texMask; mask != 0U;) {
        const int i = std::countr_zero(mask);
        mask &= static_cast<uint8_t>(mask - 1U);
        const std::size_t idx = static_cast<std::size_t>(i);

        bool svgSizeChanged = false;
        // Staged, not committed until rasterization succeeds.
        int pendingSvgSize = m_userTextureSvgSizes[idx];
        if (const QVariant* sizeVar = texSvgSizeVars[idx]) {
            bool ok = false;
            const int v = sizeVar->toInt(&ok);
            if (ok) {
                const int clamped = qBound(kMinSvgDimension, v, kMaxSvgDimension);
                if (m_userTextureSvgSizes[idx] != clamped) {
                    pendingSvgSize = clamped;
                    svgSizeChanged = true;
                }
            }
        }

        const QVariant* texVar = texPathVars[idx];
        const bool hasTexKey = (texVar != nullptr);
        const QString incomingPath = hasTexKey ? texVar->toString() : m_userTexturePaths[idx];
        const bool pathChanged = hasTexKey && (m_userTexturePaths[idx] != incomingPath);
        const bool needsReload = pathChanged || (svgSizeChanged && !m_userTexturePaths[idx].isEmpty());

        if (needsReload) {
            // Commit path and SVG size only after a successful load so a
            // transient failure retries on the next push.
            const QString& path = pathChanged ? incomingPath : m_userTexturePaths[idx];
            const int maxDim = qBound(kMinSvgDimension, pendingSvgSize, kMaxSvgDimension);
            QImage loaded = path.isEmpty() ? QImage() : loadUserTextureFile(path, maxDim);
            if (path.isEmpty() || !loaded.isNull()) {
                if (pathChanged) {
                    m_userTexturePaths[idx] = path;
                    anyMutation = true;
                }
                if (svgSizeChanged) {
                    m_userTextureSvgSizes[idx] = pendingSvgSize;
                    anyMutation = true;
                }
                if (m_userTextureImages[idx].cacheKey() != loaded.cacheKey()) {
                    m_userTextureImages[idx] = loaded;
                    anyMutation = true;
                }
            } else {
                qCWarning(lcShaderNode) << "ShaderEffect: failed to load user texture slot" << i << "from" << path
                                        << "— keeping the previously-loaded image, and the slot will retry";
            }
        }

        if (const QVariant* wrapVar = texWrapVars[idx]) {
            const QString incomingWrap = ShaderNodeRhi::normalizeWrapMode(wrapVar->toString());
            if (m_userTextureWraps[idx] != incomingWrap) {
                m_userTextureWraps[idx] = incomingWrap;
                anyMutation = true;
            }
        }
    }

    // Re-parse complete: any pending direct-push override has now been
    // honored (or the loop above had nothing to reload). Clear the
    // dirty flag so the equality short-circuit can resume on the next
    // call. Doing this here, after the full per-slot scan, guarantees
    // the cleared-path / unchanged-params race window described on
    // `setUserTexture` is closed exactly once per intervening direct
    // push and never permanently degrades the early-return fast path.
    m_userTexturesDirectlyOverridden = false;

    if (storedParamsChanged) {
        Q_EMIT shaderParamsChanged();
    }
    if (anyMutation) {
        update();
    }
}

void ShaderEffect::setBufferShaderPath(const QString& path)
{
    // The guard reads BOTH members, not just the singular one. This setter owns
    // the plural member too (it collapses it to the one path below), so a guard
    // on m_bufferShaderPath alone early-returned while the list still held a
    // longer value: after setBufferShaderPaths({"a", "b"}), a setBufferShaderPath("a")
    // is a real narrowing to a single pass and it did nothing at all.
    const QStringList newPaths = path.isEmpty() ? QStringList() : QStringList{path};
    const bool pathsChanged = (m_bufferShaderPaths != newPaths);
    if (m_bufferShaderPath == path && !pathsChanged) {
        return;
    }
    m_bufferShaderPath = path;
    // Coalesce singular/plural updates: mutate both members then emit both
    // signals once. Previously each setter emitted `...Changed` twice and
    // scheduled two scene-graph updates when a QML binding drove the other
    // property; a single update() pass is enough.
    if (pathsChanged) {
        m_bufferShaderPaths = newPaths;
    }
    // No m_shaderDirty here: changing buffer paths reloads the BUFFER shader
    // (handled by ShaderNodeRhi's own m_bufferShaderDirty), not the main shader.
    Q_EMIT bufferShaderPathChanged();
    if (pathsChanged) {
        Q_EMIT bufferShaderPathsChanged();
    }
    update();
}

void ShaderEffect::setBufferShaderPaths(const QStringList& paths)
{
    if (m_bufferShaderPaths == paths) {
        return;
    }
    // Truncated to the pass budget in the node sync, with nothing said there
    // because that runs per frame. Warn once at the setter instead, for the same
    // reason setBufferScales does.
    if (paths.size() > kMaxBufferPasses) {
        qCWarning(lcShaderNode) << "setBufferShaderPaths: dropping" << (paths.size() - kMaxBufferPasses) << "of"
                                << paths.size() << "passes past the" << kMaxBufferPasses << "pass budget";
    }
    m_bufferShaderPaths = paths;
    const QString newPath = paths.isEmpty() ? QString() : paths.constFirst();
    const bool singularChanged = (m_bufferShaderPath != newPath);
    if (singularChanged) {
        m_bufferShaderPath = newPath;
    }
    // Main shader is unaffected — see setBufferShaderPath above.
    Q_EMIT bufferShaderPathsChanged();
    if (singularChanged) {
        Q_EMIT bufferShaderPathChanged();
    }
    update();
}

void ShaderEffect::setBufferFeedback(bool enable)
{
    if (m_bufferFeedback == enable) {
        return;
    }
    m_bufferFeedback = enable;
    Q_EMIT bufferFeedbackChanged();
    update();
}

void ShaderEffect::setBufferScale(qreal scale)
{
    const qreal clamped = qBound(PhosphorShaders::kMinBufferScale, scale, PhosphorShaders::kMaxBufferScale);
    if (qFuzzyCompare(m_bufferScale, clamped)) {
        return;
    }
    m_bufferScale = clamped;
    Q_EMIT bufferScaleChanged();
    update();
}

void ShaderEffect::setBufferScales(const QVariantList& scales)
{
    // Clamp and cap here so the stored list is what the node will use, and a
    // QML binding that re-pushes the same values compares equal below.
    //
    // The cap is silent to the shader, which simply runs fewer passes than the
    // pack asked for, so say it once here rather than leaving an author to work
    // out why their deepest levels never render.
    if (scales.size() > kMaxBufferPasses) {
        qCWarning(lcShaderNode) << "setBufferScales: dropping" << (scales.size() - kMaxBufferPasses) << "of"
                                << scales.size() << "entries past the" << kMaxBufferPasses << "pass budget";
    }
    QVariantList clamped;
    // qsizetype, matching what size() answers, rather than an int compared
    // against it on every iteration.
    for (qsizetype i = 0; i < scales.size() && i < kMaxBufferPasses; ++i) {
        // Parse with `ok`, the way every other extractor in this file does, and
        // fall back to the pack-wide scale rather than to a bound.
        //
        // BOTH bad inputs land on the MINIMUM, which is why neither can be left
        // to qBound. A non-numeric entry answers 0 from toDouble and clamps up
        // to the floor, so a typo like "0.5" in quotes rendered the pass at
        // 1/128 of the canvas instead of at half. A NaN gets there by a
        // different route and is NOT unspecified, as this comment used to say:
        // qBound(min, v, max) is qMax(min, qMin(max, v)), qMin returns NaN
        // because `max < NaN` is false, and qMax then returns min because
        // `min < NaN` is false. Checked against Qt's own qminmax.h and run.
        //
        // So a quoted number and a NaN are indistinguishable in the result, and
        // both look like a broken shader rather than a bad metadata value.
        bool ok = false;
        const double raw = scales.at(i).toDouble(&ok);
        if (!ok || !std::isfinite(raw)) {
            qCWarning(lcShaderNode) << "setBufferScales: entry" << i << "is not a finite number (" << scales.at(i)
                                    << "); using the pack-wide bufferScale" << m_bufferScale << "for that pass";
            clamped.append(m_bufferScale);
            continue;
        }
        clamped.append(qBound(PhosphorShaders::kMinBufferScale, raw, PhosphorShaders::kMaxBufferScale));
    }
    if (m_bufferScales == clamped) {
        return;
    }
    m_bufferScales = clamped;
    Q_EMIT bufferScalesChanged();
    update();
}

void ShaderEffect::setHalfFloatBuffers(bool enable)
{
    if (m_halfFloatBuffers == enable) {
        return;
    }
    m_halfFloatBuffers = enable;
    Q_EMIT halfFloatBuffersChanged();
    update();
}

void ShaderEffect::setBufferWrap(const QString& wrap)
{
    const QString use = ShaderNodeRhi::normalizeWrapMode(wrap);
    if (m_bufferWrap == use) {
        return;
    }
    m_bufferWrap = use;
    Q_EMIT bufferWrapChanged();
    update();
}

void ShaderEffect::setBufferWraps(const QStringList& wraps)
{
    // Normalize-then-guard, like setBufferWrap below and setUserTextureWrap
    // above. Comparing the RAW list let two spellings that normalize
    // identically ("" and "clamp") defeat the guard and fire a spurious
    // update() per push, and stored a token the node would normalize again
    // on every use.
    QStringList use;
    use.reserve(wraps.size());
    for (const QString& w : wraps) {
        use.append(ShaderNodeRhi::normalizeWrapMode(w));
    }
    if (m_bufferWraps == use) {
        return;
    }
    m_bufferWraps = std::move(use);
    Q_EMIT bufferWrapsChanged();
    update();
}

void ShaderEffect::setBufferFilter(const QString& filter)
{
    const QString use = ShaderNodeRhi::normalizeFilterMode(filter);
    if (m_bufferFilter == use) {
        return;
    }
    m_bufferFilter = use;
    Q_EMIT bufferFilterChanged();
    update();
}

void ShaderEffect::setBufferFilters(const QStringList& filters)
{
    // Normalize-then-guard, for the same reason as setBufferWraps above.
    QStringList use;
    use.reserve(filters.size());
    for (const QString& f : filters) {
        use.append(ShaderNodeRhi::normalizeFilterMode(f));
    }
    if (m_bufferFilters == use) {
        return;
    }
    m_bufferFilters = std::move(use);
    Q_EMIT bufferFiltersChanged();
    update();
}

// ============================================================================
// Indexed accessors — thin wrappers over the slot arrays for callers that
// already know which slot they want (keeps QML-facing Q_PROPERTYs intact while
// removing boilerplate from consumer code that iterates slots).
// ============================================================================

QVector4D ShaderEffect::customParamAt(int index) const
{
    if (index < 0 || index >= static_cast<int>(m_customParams.size())) {
        return QVector4D();
    }
    return m_customParams[index];
}

void ShaderEffect::setCustomParamAt(int index, const QVector4D& params)
{
    if (index < 0 || index >= static_cast<int>(m_customParams.size())) {
        return;
    }
    if (m_customParams[index] == params) {
        return;
    }
    m_customParams[index] = params;
    Q_EMIT customParamsChanged();
    update();
}

QColor ShaderEffect::customColorAt(int index) const
{
    if (index < 0 || index >= static_cast<int>(m_customColors.size())) {
        return QColor();
    }
    return m_customColors[index];
}

void ShaderEffect::setCustomColorAt(int index, const QColor& color)
{
    if (index < 0 || index >= static_cast<int>(m_customColors.size())) {
        return;
    }
    if (m_customColors[index] == color) {
        return;
    }
    m_customColors[index] = color;
    Q_EMIT customColorsChanged();
    update();
}

// ============================================================================
// Audio Spectrum
// ============================================================================

QVariant ShaderEffect::audioSpectrumVariant() const
{
    return QVariant::fromValue(m_audioSpectrum);
}

void ShaderEffect::setAudioSpectrumVariant(const QVariant& spectrum)
{
    // Peel the QML wrappers first, for the same reason
    // setWallpaperTextureVariant does. A JS array handed over through a
    // `createObject` initial-property map arrives as a QJSValue, and
    // `QVariant(QJSValue).toList()` answers an EMPTY list — which used to
    // clear a perfectly good spectrum without a word.
    const QVariant unwrapped = peelQmlVariant(spectrum);

    // Measured (Qt 6.11.2): QML `undefined`, an ABSENT key on a JS object, an
    // undefined `property var`, and both `Binding` shapes ALL arrive as an
    // invalid QVariant. A host letting its source go absent is the ordinary
    // way to say "no spectrum", and the setter cannot tell that apart from a
    // Binding's delivery, so invalid clears — silently, since an absent key is
    // expected rather than an error.
    if (!unwrapped.isValid()) {
        setAudioSpectrum({});
        return;
    }

    // Fast path: QVector<float> from C++ (no per-element conversion)
    if (unwrapped.metaType() == QMetaType::fromType<QVector<float>>()) {
        setAudioSpectrum(unwrapped.value<QVector<float>>());
        return;
    }

    const int typeId = unwrapped.metaType().id();
    if (typeId == QMetaType::Nullptr || typeId == QMetaType::Void) {
        // Deliberate "no spectrum" from the host.
        setAudioSpectrum({});
        return;
    }
    if (!unwrapped.canConvert<QVariantList>()) {
        // Valid but not a list (a QString, a number, an object): converting
        // would silently yield an empty vector and drop the live spectrum.
        qCWarning(lcShaderNode) << "ShaderEffect: audioSpectrum written with an unconvertible value of type"
                                << unwrapped.metaType().name() << "— keeping the previous spectrum";
        return;
    }

    // Slow path: QVariantList from QML (JS array). Compare clamped values in
    // place before mutating m_audioSpectrum so unchanged frames allocate nothing.
    const QVariantList list = unwrapped.toList();
    const qsizetype count = list.size();
    if (m_audioSpectrum.size() == count) {
        bool equal = true;
        for (qsizetype i = 0; i < count; ++i) {
            bool ok = false;
            const float f = list.at(i).toFloat(&ok);
            const float clamped = ok ? clampAudioSample(f) : 0.0f;
            if (m_audioSpectrum.at(i) != clamped) {
                equal = false;
                break;
            }
        }
        if (equal) {
            return;
        }
    }
    m_audioSpectrum.resize(count);
    float* dst = m_audioSpectrum.data();
    for (qsizetype i = 0; i < count; ++i) {
        bool ok = false;
        const float f = list.at(i).toFloat(&ok);
        dst[i] = ok ? clampAudioSample(f) : 0.0f;
    }
    Q_EMIT audioSpectrumChanged();
    update();
}

void ShaderEffect::setAudioSpectrum(const QVector<float>& spectrum)
{
    setAudioSpectrumSpan(std::span<const float>(spectrum.constData(), static_cast<std::size_t>(spectrum.size())));
}

void ShaderEffect::setAudioSpectrumSpan(std::span<const float> spectrum)
{
    // Compare post-clamp values in place before mutating so unchanged or
    // identically clamped frames perform zero heap allocations, and reuse
    // m_audioSpectrum capacity when uniquely owned.
    const qsizetype count = static_cast<qsizetype>(spectrum.size());
    if (m_audioSpectrum.size() == count) {
        bool equal = true;
        for (qsizetype i = 0; i < count; ++i) {
            if (m_audioSpectrum.at(i) != clampAudioSample(spectrum[static_cast<std::size_t>(i)])) {
                equal = false;
                break;
            }
        }
        if (equal) {
            return;
        }
    }
    m_audioSpectrum.resize(count);
    float* dst = m_audioSpectrum.data();
    for (qsizetype i = 0; i < count; ++i) {
        dst[i] = clampAudioSample(spectrum[static_cast<std::size_t>(i)]);
    }
    Q_EMIT audioSpectrumChanged();
    update();
}

// ============================================================================
// User Textures
// ============================================================================

void ShaderEffect::setUserTexture(int slot, const QImage& image)
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        qCWarning(lcShaderNode) << "setUserTexture: slot" << slot << "out of range [0," << (kMaxUserTextures - 1)
                                << "]";
        return;
    }
    // Value-changed guard: identity image push is a no-op. Without
    // this, repeated calls with the same QImage clobber
    // `m_userTexturePaths[slot]` on every call, so a caller that mixes
    // `setUserTexture(slot, img)` with `setShaderParams({"uTextureN":
    // "..."})` of the SAME path triggers a fresh disk reload on every
    // params push (path-change detection sees the now-empty cache and
    // assumes the path is new). Mirrors the existing cacheKey guard in
    // `ShaderNodeRhi::setUserTexture` (shadernoderhisetters.cpp ShaderNodeRhi::setUserTexture).
    if (m_userTextureImages[slot].cacheKey() == image.cacheKey()) {
        return;
    }
    m_userTextureImages[slot] = image;
    // Clear the cached path so a subsequent setShaderParams call with
    // the previously-cached path correctly forces a reload from disk.
    // Without this, a caller that mixes the direct image setter with
    // params-driven loads would see the directly-set image silently
    // persist when the next params push happens to repeat the old path
    // (path-change detection thinks nothing changed). The guard above
    // ensures this clear only fires when the image actually changed.
    m_userTexturePaths[slot].clear();
    // Companion to the cleared path: signal `setShaderParams` to bypass
    // its `m_shaderParams == params` early-return on the next call.
    // Without this, the byte-equal-params fast path would skip the
    // re-parse and the cleared `uTextureN` cached path would never get
    // a chance to reload — the directly-set QImage above would silently
    // persist past a re-push of the same params map. The flag is reset
    // at the end of the parse branch in `setShaderParams` so the
    // bypass costs at most one extra parse per intervening direct push.
    m_userTexturesDirectlyOverridden = true;
    // Symmetric reset of the companion path-only state: clearing the path
    // without resetting svgSize/wrap would leave stale per-slot settings
    // that silently re-apply if a later setShaderParams reattaches the
    // same path (path-change branch sees an empty cached path and triggers
    // the load, but the prior svgSize/wrap would persist). Reset both to
    // their library defaults so each setUserTexture pushes a fully-fresh
    // slot.
    // The same constant the constructor fills the array with, so a reset and a
    // fresh item agree by construction.
    m_userTextureSvgSizes[slot] = kDefaultUserTextureSvgSize;
    m_userTextureWraps[slot] = QStringLiteral("clamp");
    update();
}

void ShaderEffect::setUserTextureWrap(int slot, const QString& wrap)
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        qCWarning(lcShaderNode) << "setUserTextureWrap: slot" << slot << "out of range [0," << (kMaxUserTextures - 1)
                                << "]";
        return;
    }
    // Mirror ShaderNodeRhi::setUserTextureWrap's normalize-then-guard order so
    // the value stored here is the one the node holds; otherwise
    // syncBasePropertiesToNode re-pushes every paint and ShaderNodeRhi's
    // value-changed guard fails on the lexical mismatch. NOT a case fold:
    // normalizeWrapMode compares exactly, so a capitalized "Repeat" is not
    // recognized and lands on the "clamp" default like any other unknown
    // token. Both sides agreeing on that is the point.
    const QString normalized = ShaderNodeRhi::normalizeWrapMode(wrap);
    if (m_userTextureWraps[slot] == normalized) {
        return;
    }
    m_userTextureWraps[slot] = normalized;
    update();
}

// ============================================================================
// Wallpaper Texture
// ============================================================================

QImage ShaderEffect::wallpaperTexture() const
{
    QMutexLocker lock(&m_wallpaperTextureMutex);
    return m_wallpaperTexture;
}

void ShaderEffect::setWallpaperTexture(const QImage& image)
{
    {
        QMutexLocker lock(&m_wallpaperTextureMutex);
        if (m_wallpaperTexture.cacheKey() == image.cacheKey()) {
            return;
        }
        m_wallpaperTexture = image;
    }
    Q_EMIT wallpaperTextureChanged();
    update();
}

QVariant ShaderEffect::wallpaperTextureVariant() const
{
    return QVariant::fromValue(wallpaperTexture());
}

void ShaderEffect::setWallpaperTextureVariant(const QVariant& texture)
{
    // Unwrapped, not just converted. Measured delivery shapes (Qt 6.11.2):
    //
    //   - a direct assignment, a `createObject` initial-property map, and a
    //     C++ `setProperty` all deliver a plain QVariant(QImage);
    //   - QML `null` arrives as a VALID std::nullptr_t;
    //   - QML `undefined`, an ABSENT key on a JS object, an undefined
    //     `property var`, and BOTH `Binding` shapes (the
    //     `Binding { target: …; property: … }` element and
    //     `Binding on wallpaperTexture`) ALL arrive as an INVALID QVariant
    //     carrying no payload. Retyping the property to QVariant did not
    //     rescue the Binding forms; only a direct write delivers the image.
    //
    // Those last two groups are INDISTINGUISHABLE here: a host clearing its
    // backdrop by letting a key go absent looks exactly like a Binding firing.
    // Invalid therefore clears, which is right for the clear and cannot be
    // defended against for the Binding. That is why the QML-source sweep test
    // is the guard against a host driving one property from both a direct
    // assignment and a Binding — this setter structurally cannot catch it. The
    // sweep has to cover EVERY tier that hosts one of these items, not only the
    // app tree: it read the app's sources alone for a while, which left
    // phosphor-surface-quick's SurfaceDecoration.qml, the file the regression
    // lived in, outside the guard that names it.
    //
    // A JS-side expression can still hand over a QJSValue, and a QVariant
    // nested in a QVariant is cheap to survive, so the peel below stays as
    // belt-and-braces defensive code rather than a handler for a shape we have
    // measured. value<QImage>() answers null for either wrapper, which is how
    // a real backdrop would turn into the pack's no-backdrop fallback with
    // nothing logged anywhere.
    const QVariant unwrapped = peelQmlVariant(texture);

    // Invalid, `null`, `undefined`, or an absent key: a host with no backdrop.
    // That is the ordinary "nothing behind this surface" state, not an error,
    // and resolves to a null image without warning.
    const int typeId = unwrapped.metaType().id();
    if (!unwrapped.isValid() || typeId == QMetaType::Nullptr || typeId == QMetaType::Void) {
        setWallpaperTexture(QImage());
        return;
    }
    if (!unwrapped.canConvert<QImage>()) {
        // Valid but not an image (a QString, a QUrl, a number). Clearing is
        // still the honest answer — there is no image here — but it must not
        // happen silently, which is the whole failure class this path exists
        // to close.
        qCWarning(lcShaderNode) << "ShaderEffect: wallpaperTexture written with an unconvertible value of type"
                                << unwrapped.metaType().name() << "— clearing the texture";
        setWallpaperTexture(QImage());
        return;
    }

    setWallpaperTexture(unwrapped.value<QImage>());
}

void ShaderEffect::setUseWallpaper(bool use)
{
    if (m_useWallpaper == use) {
        return;
    }
    m_useWallpaper = use;
    Q_EMIT useWallpaperChanged();
    update();
}

void ShaderEffect::setUseDepthBuffer(bool use)
{
    if (m_useDepthBuffer == use) {
        return;
    }
    m_useDepthBuffer = use;
    Q_EMIT useDepthBufferChanged();
    update();
}

void ShaderEffect::setGridSubdivisions(int subdivisions)
{
    const int clamped = qBound(0, subdivisions, ShaderNodeRhi::kMaxGridSubdivisions);
    if (m_gridSubdivisions == clamped) {
        return;
    }
    m_gridSubdivisions = clamped;
    Q_EMIT gridSubdivisionsChanged();
    update();
}

} // namespace PhosphorRendering
