// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "core_internal.h"

#include <PhosphorRendering/ShaderCompiler.h>
#include <PhosphorShaders/CustomParamsKey.h>
#include <PhosphorShaders/ShaderParamPreamble.h>

#include <QFile>
#include <QFileInfo>
#include <QTextStream>

#include <algorithm>
#include <cmath>

namespace PhosphorRendering {

// ============================================================================
// Uniform Extension
// ============================================================================

void ShaderPass::setUniformExtension(std::shared_ptr<PhosphorShaders::IUniformExtension> extension)
{
    // Early-return only if the pointer AND the reported extension size match.
    // Comparing purely by pointer (as an earlier revision did) would skip the
    // UBO resize path whenever a consumer mutated an existing extension in
    // place and re-pushed the same shared_ptr to signal "my size changed" —
    // the GPU UBO would stay at the old size while write() scribbled past the
    // end. ShaderEffect::updatePaintNode pushes the extension every frame, so
    // this guard still covers the common no-change case.
    const int newSize = extension ? extension->extensionSize() : 0;
    const int oldSize = m_uniformExtension ? m_uniformExtension->extensionSize() : 0;
    if (extension == m_uniformExtension && newSize == oldSize) {
        return;
    }
    m_uniformExtension = std::move(extension);
    // Force UBO recreation with new size on next prepare()
    m_ubo.reset();
    m_initialized = false;
    m_didFullUploadOnce = false;
    // The prepare() init block (gated on !m_initialized) unconditionally
    // recreates the fullscreen-quad VBO, but the quad upload is gated on
    // !m_vboUploaded. Clear it here so the recreated VBO is repopulated;
    // otherwise a runtime extension attach/swap/resize after the first frame
    // would draw the quad from an uninitialized vertex buffer (blank/garbage).
    // Mirrors releaseRhiResources(), which resets the same buffers.
    m_vboUploaded = false;
    // The recreated UBO starts uninitialized. Mark uniforms dirty so the next
    // upload takes the full-upload path (which is gated on m_uniformsDirty) and
    // re-writes the base region. Without this, a resize landing on an
    // otherwise-clean frame would recreate m_ubo, then hit the
    // m_uniformsDirty==false branch and leave the base region uninitialized
    // (garbage uniforms). Mirrors releaseRhiResources(), which resets the same
    // trio and also sets m_uniformsDirty.
    m_uniformsDirty = true;
    // Resize staging buffer to match. Keep capacity to avoid churn if the size
    // oscillates. Actual memset/fill happens on upload.
    m_extensionStaging.resize(newSize);
    resetAllBindingsAndPipelines();
}

// ============================================================================
// Timing / Resolution / Mouse Setters
// ============================================================================

void ShaderPass::setTime(double time)
{
    if (m_time == time) {
        return;
    }
    m_time = time;
    m_uniformsDirty = true;
    m_timeDirty = true;
    const float newTimeHi =
        static_cast<float>(std::floor(time / PhosphorShaders::kShaderTimeWrap) * PhosphorShaders::kShaderTimeWrap);
    if (newTimeHi != m_timeHi) {
        m_timeHi = newTimeHi;
        m_timeHiDirty = true;
    }
}

void ShaderPass::setTimeDelta(float delta)
{
    if (m_timeDelta == delta) {
        return;
    }
    m_timeDelta = delta;
    m_uniformsDirty = true;
    m_timeDirty = true;
}

void ShaderPass::setFrame(int frame)
{
    if (m_frame == frame) {
        return;
    }
    m_frame = frame;
    m_uniformsDirty = true;
    m_timeDirty = true;
}

void ShaderPass::setResolution(float width, float height)
{
    m_resolutionExplicit = true;
    if (m_width != width || m_height != height) {
        m_width = width;
        m_height = height;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setMousePosition(const QPointF& pos)
{
    if (m_mousePosition == pos) {
        return;
    }
    m_mousePosition = pos;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

void ShaderPass::setIsReversed(bool reverse)
{
    if (m_isReversed == reverse) {
        return;
    }
    m_isReversed = reverse;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

void ShaderPass::setLegSeed(float seed)
{
    if (m_legSeed == seed) {
        return;
    }
    m_legSeed = seed;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

// ============================================================================
// Custom Params (indexed API)
// ============================================================================

void ShaderPass::setCustomParams(int index, const QVector4D& params)
{
    if (index < 0 || index >= kMaxCustomParams) {
        return;
    }
    if (m_customParams[index] == params) {
        return;
    }
    m_customParams[index] = params;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

// ============================================================================
// Custom Colors (indexed API)
// ============================================================================

void ShaderPass::setCustomColor(int index, const QColor& color)
{
    if (index < 0 || index >= kMaxCustomColors) {
        return;
    }
    if (m_customColors[index] == color) {
        return;
    }
    m_customColors[index] = color;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

// ============================================================================
// Surface-only state
// ============================================================================
//
// Each of these lands in the surface UBO's scene region (a SurfaceUniformProfile
// reads them from UboFrameState; a BaseUniformProfile ignores them), so they
// mark m_sceneDataDirty just like the custom params/colors above.

void ShaderPass::setSurfaceOpacity(float opacity)
{
    if (m_surfaceOpacity != opacity) {
        m_surfaceOpacity = opacity;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setSurfaceScale(float scale)
{
    if (m_surfaceScale != scale) {
        m_surfaceScale = scale;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setSurfaceFocused(bool focused)
{
    if (m_surfaceFocused != focused) {
        m_surfaceFocused = focused;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setSurfaceSize(float width, float height)
{
    if (m_surfaceSize[0] != width || m_surfaceSize[1] != height) {
        m_surfaceSize[0] = width;
        m_surfaceSize[1] = height;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setBackdropRect(float x, float y, float w, float h)
{
    if (m_backdropRect[0] == x && m_backdropRect[1] == y && m_backdropRect[2] == w && m_backdropRect[3] == h) {
        return;
    }
    m_backdropRect[0] = x;
    m_backdropRect[1] = y;
    m_backdropRect[2] = w;
    m_backdropRect[3] = h;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

void ShaderPass::setOutputColor(bool isLinear, float peak, const std::array<float, 12>& fromSrgb)
{
    const float safePeak = (std::isfinite(peak) && peak > 1.0f) ? peak : 1.0f;
    const std::array<float, 2> info{isLinear ? 1.0f : 0.0f, safePeak};
    if (m_outputInfo == info && m_outputColorMatrix == fromSrgb) {
        return;
    }
    m_outputInfo = info;
    m_outputColorMatrix = fromSrgb;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

void ShaderPass::setSurfaceFrameTopLeft(float x, float y)
{
    if (m_surfaceFrameTopLeft[0] != x || m_surfaceFrameTopLeft[1] != y) {
        m_surfaceFrameTopLeft[0] = x;
        m_surfaceFrameTopLeft[1] = y;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setSurfaceFrameSize(float width, float height)
{
    if (m_surfaceFrameSize[0] != width || m_surfaceFrameSize[1] != height) {
        m_surfaceFrameSize[0] = width;
        m_surfaceFrameSize[1] = height;
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

// ============================================================================
// App Fields
// ============================================================================

void ShaderPass::setAppField0(int value)
{
    // A profile that doesn't expose the app-field slots must never see them
    // marked dirty: its dirtyRegions() could otherwise emit a K_APP_FIELDS
    // region past the end of a leaner UBO. Gate on the profile's declared
    // capability so only profiles that own appField0/1 pay the granular path.
    if (!m_uboProfile->hasAppFields()) {
        return;
    }
    if (m_appField0 == value) {
        return;
    }
    m_appField0 = value;
    m_uboProfile->setAppField0(value);
    m_uniformsDirty = true;
    // Use the granular K_APP_FIELDS region (8 bytes) instead of the full
    // scene header (~592 bytes). Phosphor updates these on every hover.
    m_appFieldsDirty = true;
}

void ShaderPass::setAppField1(int value)
{
    if (!m_uboProfile->hasAppFields()) {
        return;
    }
    if (m_appField1 == value) {
        return;
    }
    m_appField1 = value;
    m_uboProfile->setAppField1(value);
    m_uniformsDirty = true;
    m_appFieldsDirty = true;
}

// ============================================================================
// Extra Bindings (consumer-managed)
// ============================================================================

bool ShaderPass::setExtraBinding(int binding, QRhiTexture* texture, QRhiSampler* sampler)
{
    // The allowed range (binding 1 plus 17..kMaxConsumerBinding) is defined
    // as a public helper in ShaderPass.h (isConsumerBinding) so consumers
    // can query the policy without duplicating the range table.
    if (!isConsumerBinding(binding)) {
        qCWarning(lcShaderPass) << "setExtraBinding: binding" << binding << "out of allowed range ("
                                << kFirstFreeConsumerBinding << "or" << (kReservedBindingRangeEnd + 1) << "-"
                                << kMaxConsumerBinding << ") — ignored";
        return false;
    }
    // Idempotent re-registration: skip the SRB/pipeline teardown when the
    // stored (texture, sampler) pair already matches. Without this guard,
    // consumers that re-push the same pointers every frame (common during
    // steady-state rendering) would trigger a full pipeline rebuild on every
    // frame.
    const uint32_t bit = uint32_t{1} << static_cast<unsigned>(binding);
    ExtraBinding& slot = m_extraBindings[static_cast<std::size_t>(binding)];
    if ((m_extraBindingsMask & bit) != 0 && slot.texture == texture && slot.sampler == sampler) {
        return true;
    }
    slot = ExtraBinding{texture, sampler};
    m_extraBindingsMask |= bit;
    resetAllBindingsAndPipelines();
    return true;
}

bool ShaderPass::removeExtraBinding(int binding)
{
    if (!isConsumerBinding(binding)) {
        return false;
    }
    const uint32_t bit = uint32_t{1} << static_cast<unsigned>(binding);
    if ((m_extraBindingsMask & bit) == 0) {
        return false;
    }
    m_extraBindingsMask &= ~bit;
    m_extraBindings[static_cast<std::size_t>(binding)] = ExtraBinding{};
    resetAllBindingsAndPipelines();
    return true;
}

// ============================================================================
// Audio / User Texture / Wallpaper Setters
// ============================================================================

void ShaderPass::setGridSubdivisions(int subdivisions)
{
    const int clamped = qBound(0, subdivisions, kMaxGridSubdivisions);
    if (clamped == m_gridSubdivisions) {
        return;
    }
    m_gridSubdivisions = clamped;
    // The mesh and the pipeline topology both depend on this: drop the grid
    // buffers so prepare() rebuilds them at the new density, and the image
    // pipeline so it is recreated with the matching topology (TriangleStrip
    // for the quad, Triangles for a grid). SRB is untouched — bindings do
    // not change with geometry. A latched create failure gets a fresh try at
    // the new density.
    m_gridVbo.reset();
    m_gridIbo.reset();
    m_gridIndexCount = 0;
    m_gridUploaded = false;
    m_gridBuffersFailed = false;
    m_pipeline.reset();
}

void ShaderPass::setAudioSpectrum(const QVector<float>& spectrum)
{
    setAudioSpectrumSpan(std::span<const float>(spectrum.constData(), static_cast<std::size_t>(spectrum.size())));
}

void ShaderPass::setAudioSpectrumSpan(std::span<const float> spectrum)
{
    const qsizetype count = static_cast<qsizetype>(spectrum.size());
    if (m_audioSpectrum.size() == count
        && std::equal(m_audioSpectrum.cbegin(), m_audioSpectrum.cend(), spectrum.begin())) {
        return;
    }
    m_audioSpectrum.resize(count);
    if (count > 0) {
        std::copy_n(spectrum.data(), static_cast<std::size_t>(count), m_audioSpectrum.data());
    }
    m_audioSpectrumDirty = true;
    m_uniformsDirty = true;
    m_sceneDataDirty = true; // iAudioSpectrumSize lives in scene-header region
}

void ShaderPass::setUserTexture(int slot, const QImage& image)
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        return;
    }
    if (m_userTextureImages[slot].cacheKey() == image.cacheKey()) {
        return;
    }
    m_userTextureImages[slot] = image;
    m_userTextureDirty[slot] = true;
    // A NEW image gets a fresh clamp warning. The latch is not keyed on size, so without this a
    // second, differently-oversized image at the same slot reports nothing and the one surviving
    // journal line names a size that is no longer the one being clamped. Exactly once per supplied
    // image, because the arm only runs while the slot is dirty.
    m_userTextureClampWarned[static_cast<size_t>(slot)] = false;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

bool ShaderPass::setUserTextureWrap(int slot, const QString& wrap)
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        return false;
    }
    const QString use = normalizeWrapMode(wrap);
    if (m_userTextureWraps[slot] == use) {
        return false;
    }
    m_userTextureWraps[slot] = use;
    m_userTextureSamplers[slot].reset();
    resetAllBindingsAndPipelines();
    return true;
}

void ShaderPass::setSourceTextureOverride(bool active)
{
    if (!m_sourceTextureOverride && !active) {
        return;
    }
    const bool overrideCleared = m_sourceTextureOverride && !active;
    m_sourceTextureOverride = active;
    m_pendingSourceTexture = nullptr;
    m_lastSourceRhiTexture = nullptr;
    resetAllBindingsAndPipelines();
    if (overrideCleared) {
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
        requestAnotherFrame();
    }
}

void ShaderPass::setExternalSourceTexture(QRhiTexture* texture)
{
    m_pendingSourceTexture = texture;
    if (m_sourceTextureOverride && texture != m_lastSourceRhiTexture && m_lastSourceRhiTexture != nullptr) {
        m_lastSourceRhiTexture = nullptr;
        resetAllBindingsAndPipelines();
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::setExternalUserTexture(int slot, QRhiTexture* texture, QRhiSampler* sampler)
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        return;
    }
    const size_t idx = static_cast<size_t>(slot);
    const bool wasActive = m_externalUserTextureActive[idx];
    m_externalUserTextureActive[idx] = true;
    m_pendingExternalUserTextures[idx] = texture;
    m_pendingExternalUserSamplers[idx] = sampler;
    const bool textureChangedFromLive =
        m_lastExternalUserTextures[idx] != nullptr && texture != m_lastExternalUserTextures[idx];
    const bool samplerChangedFromLive =
        m_lastExternalUserSamplers[idx] != nullptr && sampler != m_lastExternalUserSamplers[idx];
    if (!wasActive || textureChangedFromLive || samplerChangedFromLive) {
        m_lastExternalUserTextures[idx] = nullptr;
        m_lastExternalUserSamplers[idx] = nullptr;
        resetAllBindingsAndPipelines();
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::clearExternalUserTexture(int slot)
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        return;
    }
    const size_t idx = static_cast<size_t>(slot);
    if (!m_externalUserTextureActive[idx]) {
        return;
    }
    m_externalUserTextureActive[idx] = false;
    m_pendingExternalUserTextures[idx] = nullptr;
    m_pendingExternalUserSamplers[idx] = nullptr;
    m_lastExternalUserTextures[idx] = nullptr;
    m_lastExternalUserSamplers[idx] = nullptr;
    m_warnedExternalUserForeignRhi[idx] = false;
    resetAllBindingsAndPipelines();
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

bool ShaderPass::hasExternalUserTexture(int slot) const
{
    if (slot < 0 || slot >= kMaxUserTextures) {
        return false;
    }
    return m_externalUserTextureActive[static_cast<size_t>(slot)];
}

void ShaderPass::setExternalBackdropTexture(QRhiTexture* texture, QRhiSampler* sampler)
{
    const bool wasActive = m_externalBackdropActive;
    m_externalBackdropActive = true;
    m_pendingExternalBackdropTexture = texture;
    m_pendingExternalBackdropSampler = sampler;
    const bool textureChangedFromLive =
        m_lastExternalBackdropTexture != nullptr && texture != m_lastExternalBackdropTexture;
    const bool samplerChangedFromLive =
        m_lastExternalBackdropSampler != nullptr && sampler != m_lastExternalBackdropSampler;
    if (!wasActive || textureChangedFromLive || samplerChangedFromLive) {
        m_lastExternalBackdropTexture = nullptr;
        m_lastExternalBackdropSampler = nullptr;
        resetAllBindingsAndPipelines();
        m_uniformsDirty = true;
        m_sceneDataDirty = true;
    }
}

void ShaderPass::clearExternalBackdropTexture()
{
    if (!m_externalBackdropActive) {
        return;
    }
    m_externalBackdropActive = false;
    m_pendingExternalBackdropTexture = nullptr;
    m_pendingExternalBackdropSampler = nullptr;
    m_lastExternalBackdropTexture = nullptr;
    m_lastExternalBackdropSampler = nullptr;
    m_warnedExternalBackdropForeignRhi = false;
    resetAllBindingsAndPipelines();
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

void ShaderPass::setBlendMode(BlendMode mode)
{
    if (m_blendMode == mode) {
        return;
    }
    m_blendMode = mode;
    m_pipeline.reset();
}

void ShaderPass::setWallpaperTexture(const QImage& image)
{
    if (m_wallpaperImage.cacheKey() == image.cacheKey()) {
        return;
    }
    m_wallpaperImage = image;
    m_wallpaperDirty = true;
    // The texture upload itself goes through m_wallpaperDirty. The UBO still
    // has to follow, because the surface profile derives uHasBackdrop from
    // wallpaperBindingLive(), which reads the image's nullness — swapping a
    // real wallpaper for a null one (or back) moves the gate.
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

bool ShaderPass::setUseWallpaper(bool use)
{
    if (m_useWallpaper == use) {
        return false;
    }
    m_useWallpaper = use;
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
    resetAllBindingsAndPipelines();
    return true;
}

bool ShaderPass::setUseDepthBuffer(bool use)
{
    if (m_useDepthBuffer == use) {
        return false;
    }
    m_useDepthBuffer = use;
    m_depthTexture.reset();
    m_depthSampler.reset();
    clearDepthCreateFailure();
    resetBufferTargets();
    return true;
}

// ============================================================================
// Buffer Shader Path / Feedback / Scale / Wrap / Filter
// ============================================================================

void ShaderPass::invalidateBufferShaders()
{
    const bool wasUsingBaked = m_usingBakedBufferShaders;
    m_usingBakedBufferShaders = false;
    m_bakedBufferPassCount = 0;
    m_bufferShaderDirty = true;
    m_bufferShaderReady = false;
    m_bufferShaderRetries = 0;
    m_bufferFragmentShaderSource.clear();
    m_bufferFragmentShader = QShader();
    m_multiBufferShadersReady = false;
    m_multiBufferShaderDirty = true;
    m_multiBufferShaderRetries = 0;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        m_multiBufferFragmentShaders[i] = QShader();
    }
    if (wasUsingBaked) {
        resetBufferTargets();
    }
    // The retry counters go back to zero with the rest. A pass that exhausted its
    // budget against a source that has since been fixed on disk has to get the
    // budget back, or the reload it was the point of cannot recover it.
}

void ShaderPass::setBufferShaderPath(const QString& path)
{
    if (path.isEmpty()) {
        if (m_bufferPaths.isEmpty() && !m_usingBakedBufferShaders) {
            return;
        }
        setBufferShaderPaths({});
        return;
    }
    if (!m_usingBakedBufferShaders && m_bufferPaths.size() == 1 && m_bufferPaths.constFirst() == path) {
        return;
    }
    setBufferShaderPaths(QStringList{path});
}

void ShaderPass::setBufferShaderPaths(const QStringList& paths)
{
    qsizetype effectiveCount = qMin(paths.size(), static_cast<qsizetype>(kMaxBufferPasses));
    // Drop only TRAILING empties (the common pad-to-kMaxBufferPasses case). An
    // INTERIOR empty must keep its slot: m_bufferWraps / m_bufferFilters are
    // indexed positionally against this list, so compacting an interior gap
    // (the old behavior) shifted every later buffer onto the wrong wrap and
    // filter — the exact misalignment the metadata parsers keep every entry in
    // place to prevent. An interior empty is a malformed pack, and the bake
    // then fails CLOSED FOR THE WHOLE CHAIN rather than per slot:
    // bakeBufferShaders clears allOk and breaks on the first empty source, so
    // the multi-buffer bake fails, retries once and gives up. That is the
    // right outcome, and it is a louder one than "per slot" suggested.
    while (effectiveCount > 0 && paths.at(effectiveCount - 1).isEmpty()) {
        --effectiveCount;
    }
    if (!m_usingBakedBufferShaders && m_bufferPaths.size() == effectiveCount) {
        bool equal = true;
        for (qsizetype i = 0; i < effectiveCount; ++i) {
            if (m_bufferPaths.at(i) != paths.at(i)) {
                equal = false;
                break;
            }
        }
        if (equal) {
            return;
        }
    }
    m_usingBakedBufferShaders = false;
    m_bakedBufferPassCount = 0;
    m_bufferPaths.resize(effectiveCount);
    for (qsizetype i = 0; i < effectiveCount; ++i) {
        m_bufferPaths[i] = paths.at(i);
    }
    m_bufferPath = m_bufferPaths.isEmpty() ? QString() : m_bufferPaths.constFirst();

    qCDebug(lcShaderPass) << "ShaderPass setBufferShaderPaths count=" << m_bufferPaths.size()
                          << "multiBufferMode=" << (m_bufferPaths.size() > 1);

    m_bufferShaderDirty = true;
    m_bufferShaderReady = false;
    m_bufferShaderRetries = 0;
    m_bufferFragmentShaderSource.clear();
    m_bufferFragmentShader = QShader();
    m_multiBufferShadersReady = false;
    m_multiBufferShaderDirty = true;
    m_multiBufferShaderRetries = 0;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        m_multiBufferFragmentShaders[i] = QShader();
    }
    // Single-buffer mode is loaded lazily inside bakeBufferShaders() during
    // prepare(); the multi-buffer branch already does so. Loading shader
    // source synchronously from this setter would do disk I/O on whatever
    // thread called us (the RENDER thread, during sync: under the threaded
    // render loop, which is the Wayland default, updatePaintNode runs there
    // with the GUI thread blocked — see the threading contract at the top of
    // ShaderNodeRhi.h),
    // and the work is duplicated by bakeBufferShaders' single-path branch
    // anyway. m_bufferShaderDirty=true above is enough to trigger the
    // deferred load on the next prepare().

    // The shared teardown, not a hand-rolled copy of it. The list this used to spell out was
    // member-for-member what resetBufferTargets drops, MINUS the two dirty flags it arms —
    // and those are the point: iChannelResolution is resolved from the live buffer textures
    // during the UBO upload, which is gated on m_uniformsDirty, so without them a pack
    // switch left the GPU holding the departed passes' resolutions. The rebuild normally
    // re-arms them, but it is not reached when the new path list is EMPTY, and all THREE
    // multipass-disable paths pass {} — surfaceanimator_shaderattach.cpp,
    // pointerpreviewcontroller.cpp and the shader-render pointer driver. Each pushes it
    // through ShaderEffect::setBufferShaderPaths, which reaches this node setter from
    // syncBasePropertiesToNode rather than directly.
    //
    // ONE-FRAME CONSEQUENCE on a NON-empty A→B switch, recorded so it is not rediscovered as
    // a regression: syncBaseUniforms runs before ensureBufferTarget in prepare(), so on the
    // first frame after the switch the new textures do not exist yet and the armed
    // scene-header upload publishes (1,1) into every iChannelResolution slot, where the
    // hand-rolled teardown left the departed pack's size standing for that frame.
    //
    // Both of syncBaseUniforms' routes land on that (1,1), which is worth spelling out because
    // an earlier version of this note named only one and named the wrong one for the common
    // case: with a MULTIPASS B, m_bufferPaths already holds B's list, so numChannels is B's
    // pass count and the fallback comes from the per-pass null-texture else; numChannels is 0
    // only when B is single-pass, since this setter clears m_bufferShaderReady.
    //
    // Neither value is the right one, and the same publish already happened on any switch that
    // also changed a param or a color, since syncBasePropertiesToNode pushes those first. The
    // underlying ordering — channel sizes published before the pass that resolves them — is
    // older than this call and is where a fix would belong.
    resetBufferTargets();
}

void ShaderPass::setBufferFeedback(bool enable)
{
    if (m_bufferFeedback == enable) {
        return;
    }
    m_bufferFeedback = enable;
    m_bufferPipeline.reset();
    m_bufferSrb.reset();
    m_bufferSrbB.reset();
    m_srb.reset();
    m_srbB.reset();
    // The MAIN pipeline goes with the main SRB it was built against, which this
    // used to leave standing. Not a crash: Qt's contract binds the two at
    // create() time and does not require the bindings object to outlive the
    // pipeline. It is dropped for the same reason resetAllBindingsAndPipelines
    // drops it, so a pipeline never outlives the bindings it names, and a reader
    // is never left deciding whether this one case is the exception.
    m_pipeline.reset();
    m_bufferTextureB.reset();
    m_bufferRenderTargetB.reset();
    m_bufferRenderPassDescriptorB.reset();
    m_bufferFeedbackCleared = false;
    // iFrame calculation in syncBaseUniforms() depends on m_bufferFeedback +
    // m_bufferFeedbackCleared. Toggling feedback changes that expression, so
    // the K_TIME_BLOCK (which hosts iFrame) must be re-uploaded next frame.
    m_timeDirty = true;
    m_uniformsDirty = true;
}

void ShaderPass::setBufferScale(qreal scale)
{
    const qreal clamped = qBound(PhosphorShaders::kMinBufferScale, scale, PhosphorShaders::kMaxBufferScale);
    // Compare the SINGLE value only, never the per-pass slots. This runs before
    // setBufferScales in the sync order (ShaderEffect::updatePaintNode), and that
    // call re-diverges the slots this one seeds, so comparing the slots here sees
    // its own seed undone every frame and reallocates every buffer target twice
    // per frame for any pack that declares `bufferScales`.
    // A pack that DROPS its per-pass scales still re-flattens: setBufferScales is
    // pushed unconditionally with an empty list, and its past-the-end fallback for
    // every slot is m_bufferScale.
    if (qFuzzyCompare(m_bufferScale, clamped)) {
        return;
    }
    m_bufferScale = clamped;
    m_bufferScales.fill(clamped);
    resetBufferTargets();
}

// Shared body for both setBufferScales overloads, templated on how a value is
// read out of the caller's container. Named distinctively rather than given a
// generic name so a later move into a unity-built target cannot collide. This
// library is NOT unity-built today: the root CMakeLists turns CMAKE_UNITY_BUILD
// on globally and phosphor-rendering opts out on its own target.
template<typename Accessor>
static bool assignBufferPassScales(std::array<qreal, kMaxBufferPasses>& scaleSlots, qreal fallback, qsizetype count,
                                   Accessor valueAt)
{
    bool changed = false;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        const qreal use = i < count
            ? qBound(PhosphorShaders::kMinBufferScale, valueAt(i), PhosphorShaders::kMaxBufferScale)
            : fallback;
        if (!qFuzzyCompare(scaleSlots[static_cast<size_t>(i)], use)) {
            scaleSlots[static_cast<size_t>(i)] = use;
            changed = true;
        }
    }
    return changed;
}

void ShaderPass::setBufferScales(const QList<qreal>& scales)
{
    if (assignBufferPassScales(m_bufferScales, m_bufferScale, scales.size(), [&scales](qsizetype i) {
            return scales.at(i);
        })) {
        resetBufferTargets();
    }
}

void ShaderPass::setBufferScales(const QVariantList& scales)
{
    // The item holds its per-pass scales as a QVariantList and pushes them on
    // EVERY sync. Converting to QList<qreal> at the call site allocated a fresh
    // list per frame per shader item purely to be read once and discarded, so
    // read the variants in place instead.
    if (assignBufferPassScales(m_bufferScales, m_bufferScale, scales.size(), [&scales](qsizetype i) {
            return scales.at(i).toDouble();
        })) {
        resetBufferTargets();
    }
}

void ShaderPass::setHalfFloatBuffers(bool enable)
{
    if (m_halfFloatBuffers == enable) {
        return;
    }
    m_halfFloatBuffers = enable;
    // The format is baked into every buffer texture AND its render-pass
    // descriptor (pipelines are compiled against the pass format), so a flip
    // rebuilds the same set a size change does.
    resetBufferTargets();
}

void ShaderPass::setBufferTextureFormat(QRhiTexture::Format format)
{
    if (m_bufferTextureFormatOverride.has_value() && *m_bufferTextureFormatOverride == format) {
        return;
    }
    m_bufferTextureFormatOverride = format;
    m_bufferFormatUnsupportedWarned = false;
    resetBufferTargets();
}

void ShaderPass::clearBufferTextureFormat()
{
    if (!m_bufferTextureFormatOverride.has_value()) {
        return;
    }
    m_bufferTextureFormatOverride.reset();
    m_bufferFormatUnsupportedWarned = false;
    resetBufferTargets();
}

// Shared teardown for any change that invalidates the buffer-pass targets:
// size via setBufferScale or setBufferScales, texel format via
// setHalfFloatBuffers, the depth attachment via setUseDepthBuffer, and mip-ness
// via setBufferFilter / setBufferFilters (see the block that explains why a
// filter flip has to drop the textures). ensureBufferTarget's depth block calls
// it too, because its render targets hold the depth texture raw. Drops
// textures, render targets, pass descriptors, the pipelines compiled against
// them, and every SRB that references a buffer texture. ensureBufferTarget
// rebuilds lazily on the next frame.
void ShaderPass::resetBufferTargets()
{
    m_bufferTexture.reset();
    m_bufferTextureB.reset();
    m_bufferRenderTarget.reset();
    m_bufferRenderTargetB.reset();
    m_bufferRenderPassDescriptor.reset();
    m_bufferRenderPassDescriptorB.reset();
    m_bufferPipeline.reset();
    m_bufferSrb.reset();
    m_bufferSrbB.reset();
    // m_pipeline (the image pass) was compiled against m_srb, destroyed just
    // below — keep them in lockstep like resetAllBindingsAndPipelines does, or
    // the retained pipeline holds a pointer to a destroyed
    // QRhiShaderResourceBindings across a format/scale flip.
    m_pipeline.reset();
    m_srb.reset();
    m_srbB.reset();
    m_bufferFeedbackCleared = false;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        m_multiBufferTextures[i].reset();
        m_multiBufferRenderTargets[i].reset();
        m_multiBufferRenderPassDescriptors[i].reset();
        m_multiBufferPipelines[i].reset();
        m_multiBufferSrbs[i].reset();
    }
    // Every channel this node publishes through iChannelResolution has just been
    // destroyed, and that value is resolved from the live textures during the UBO
    // upload, which is gated on m_uniformsDirty. The rebuild in ensureBufferTarget
    // re-arms these too, but arming them here as well keeps the invariant local to
    // the teardown rather than resting on the rebuild being reached.
    m_uniformsDirty = true;
    m_sceneDataDirty = true;
}

bool ShaderPass::setBufferWrap(const QString& wrap)
{
    const QString use = normalizeWrapMode(wrap);
    if (m_bufferWrapDefault == use) {
        return false;
    }
    m_bufferWrapDefault = use;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        m_bufferWraps[i] = use;
        m_bufferSamplers[i].reset();
    }
    resetAllBindingsAndPipelines();
    return true;
}

bool ShaderPass::setBufferWraps(const QStringList& wraps)
{
    bool changed = false;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        const QString use = (i < wraps.size()) ? normalizeWrapMode(wraps.at(i)) : m_bufferWrapDefault;
        if (m_bufferWraps[i] != use) {
            m_bufferWraps[i] = use;
            m_bufferSamplers[i].reset();
            changed = true;
        }
    }
    if (changed) {
        resetAllBindingsAndPipelines();
    }
    return changed;
}

// A FILTER FLIP INTO OR OUT OF "mipmap" HAS TO DROP THE TEXTURES, not just the
// samplers. Mip-ness is a texture FLAG (UsedWithGenerateMips) and a level count,
// both fixed at creation, and ensureBufferTarget's create gate tests only
// null-or-size-mismatch. resetAllBindingsAndPipelines touches SRBs and pipelines
// and nothing else, so on unchanged paths the old single-level texture survived
// while ensureBufferSampler rebuilt asking for mip filtering: "mipmap" then
// sampled the base level and behaved as "linear", silently, and the post-pass
// generateMips was skipped too because it is guarded on the texture's own flag.
// Gated on mip-ness rather than on any filter change, so a nearest-to-linear flip
// stays cheap. Reachable through a same-paths metadata edit, which is the
// live-reload flow; no bundled pack declares "mipmap" today.
static bool wantsMipmapFilter(const QString& filter)
{
    return filter == QLatin1String("mipmap");
}

bool ShaderPass::setBufferFilter(const QString& filter)
{
    const QString use = normalizeFilterMode(filter);
    if (m_bufferFilterDefault == use) {
        return false;
    }
    bool mipChanged = false;
    m_bufferFilterDefault = use;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        mipChanged = mipChanged || wantsMipmapFilter(m_bufferFilters[i]) != wantsMipmapFilter(use);
        m_bufferFilters[i] = use;
        m_bufferSamplers[i].reset();
    }
    if (mipChanged) {
        resetBufferTargets();
    } else {
        resetAllBindingsAndPipelines();
    }
    return true;
}

bool ShaderPass::setBufferFilters(const QStringList& filters)
{
    bool changed = false;
    bool mipChanged = false;
    for (int i = 0; i < kMaxBufferPasses; ++i) {
        const QString use = (i < filters.size()) ? normalizeFilterMode(filters.at(i)) : m_bufferFilterDefault;
        if (m_bufferFilters[i] != use) {
            mipChanged = mipChanged || wantsMipmapFilter(m_bufferFilters[i]) != wantsMipmapFilter(use);
            m_bufferFilters[i] = use;
            m_bufferSamplers[i].reset();
            changed = true;
        }
    }
    if (mipChanged) {
        resetBufferTargets();
    } else if (changed) {
        resetAllBindingsAndPipelines();
    }
    return changed;
}

// ============================================================================
// Shader Loading (Vertex / Fragment)
// ============================================================================

bool ShaderPass::loadVertexShader(const QString& path)
{
    // Capture mtime BEFORE the read so the cache key reflects the file
    // version we actually loaded — reading mtime after loadAndExpand opens
    // a TOCTOU window where a concurrent edit lands new mtime against old
    // content in the bake cache.
    const qint64 mtime = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    QString err;
    QStringList includedPaths;
    // Read into a LOCAL and commit only once it is known good, which is what
    // loadFragmentShader below deliberately does. Assigning the member first
    // meant a FAILED load destroyed the previously installed vertex source as a
    // side effect of failing, so a transient read error left the node with no
    // vertex stage at all instead of the one it was already running.
    const QString loaded = loadAndExpandShaderTracked(path, &includedPaths, &err);
    if (loaded.isEmpty()) {
        m_shaderError = err.startsWith(QStringLiteral("Failed to open:"))
            ? QString(QStringLiteral("Failed to open vertex shader: ") + path)
            : QString(QStringLiteral("Vertex shader include: ") + err);
        return false;
    }
    m_vertexShaderSource = loaded;
    m_vertexPath = path;
    m_vertexMtime = mtime;
    // Fingerprint now, while the includes are the ones just read — see the
    // member doc for the bake-time TOCTOU this closes.
    m_vertexIncludeFp = includeFingerprint(std::move(includedPaths));
    m_usingBakedShaders = false;
    m_shaderDirty = true;
    return true;
}

bool ShaderPass::loadFragmentShader(const QString& path)
{
    // Capture mtime BEFORE the read (TOCTOU-safe cache key); see loadVertexShader.
    const qint64 mtime = QFileInfo(path).lastModified().toMSecsSinceEpoch();

    // Read raw, then apply the T1.4 entry-point assembly BEFORE include
    // expansion so an entry-only pack's generated `#include` scaffold is
    // resolved. When no scaffold is installed (animation path) or the source
    // already defines `main()` (every traditional pack), applyEntryAssembly is
    // the identity, and read+expandSource is the exact equivalent of the old
    // loadAndExpand(path). The mtime + included-paths fingerprints are unchanged;
    // the entry scaffold is folded into the bake-cache key in prepare().
    QFile fragFile(path);
    if (!fragFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        m_shaderError = QStringLiteral("Failed to open fragment shader: ") + path;
        return false;
    }
    const QString rawSource = QTextStream(&fragFile).readAll();
    const QString assembled = applyEntryAssembly(rawSource, m_entryPrologue, m_entryCandidates);

    QString err;
    QStringList includedPaths;
    QString expanded = ShaderCompiler::expandSource(assembled, QFileInfo(path).absolutePath(), m_shaderIncludePaths,
                                                    &err, &includedPaths);
    if (expanded.isEmpty()) {
        m_shaderError = err.isEmpty() ? QString(QStringLiteral("Failed to load fragment shader: ") + path)
                                      : QString(QStringLiteral("Fragment shader include: ") + err);
        return false;
    }
    // Splice the generated named-param preamble AFTER include expansion (T1.1)
    // so its `#line` fixup math, which is based on the resolver's raw line
    // positions, isn't disturbed. Empty preamble = no-op (returns the source
    // unchanged). The preamble is folded into the bake-cache key below, so a
    // cache hit can never serve SPIR-V baked with a different preamble.
    m_fragmentShaderSource = PhosphorShaders::spliceAfterVersion(expanded, m_paramPreamble);
    m_fragmentPath = path;
    m_fragmentMtime = mtime;
    m_fragmentIncludeFp = includeFingerprint(std::move(includedPaths));
    m_usingBakedShaders = false;
    m_shaderDirty = true;
    return true;
}

void ShaderPass::setEntryScaffold(const QString& prologue, const QList<PhosphorShaders::EntryCandidate>& candidates)
{
    if (m_entryPrologue == prologue && m_entryCandidates == candidates) {
        return;
    }
    m_entryPrologue = prologue;
    m_entryCandidates = candidates;
    // Like setParamPreamble: the scaffold is applied inside loadFragmentShader
    // and folded into the bake-cache key, so a change must force a reload+rebake.
    // This flag is the NODE's, not the item's, so it does not by itself cause a
    // reload. Callers must pair the call with one, which every in-tree caller
    // does by setting the scaffold inside the item's own reload block.
    if (!m_usingBakedShaders) {
        m_shaderDirty = true;
    }
}

void ShaderPass::setVertexShaderSource(const QString& source)
{
    if (m_usingBakedShaders || m_vertexShaderSource != source) {
        m_usingBakedShaders = false;
        m_vertexShaderSource = source;
        // Cleared for INLINE source too, not only for an empty one. All three are
        // part of the bake-cache key, so leaving the path and mtime standing from
        // a prior loadVertexShader made the key name a real file while the node
        // baked inline text: the node could be served another node's entry for
        // that file, or poison it with its own inline bake. Inline source has no
        // file backing, so it has no includes to fingerprint either.
        m_vertexPath.clear();
        m_vertexMtime = 0;
        m_vertexIncludeFp.clear();
        m_shaderDirty = true;
    }
}

void ShaderPass::setFragmentShaderSource(const QString& source)
{
    if (m_usingBakedShaders || m_fragmentShaderSource != source) {
        m_usingBakedShaders = false;
        m_fragmentShaderSource = source;
        // Same reason as the vertex twin above: path and mtime are cache-key
        // material and must not survive a switch to inline source.
        m_fragmentPath.clear();
        m_fragmentMtime = 0;
        m_fragmentIncludeFp.clear();
        m_shaderDirty = true;
    }
}

bool ShaderPass::setBakedShaders(const QShader& vertexShader, const QShader& fragmentShader)
{
    if (!vertexShader.isValid() || vertexShader.stage() != QShader::VertexStage) {
        qCWarning(lcShaderPass) << "setBakedShaders: rejecting invalid or non-vertex QShader";
        return false;
    }
    if (!fragmentShader.isValid() || fragmentShader.stage() != QShader::FragmentStage) {
        qCWarning(lcShaderPass) << "setBakedShaders: rejecting invalid or non-fragment QShader";
        return false;
    }
    if (m_usingBakedShaders && m_shaderReady && m_vertexShader == vertexShader && m_fragmentShader == fragmentShader) {
        m_shaderError.clear();
        return true;
    }
    m_vertexShader = vertexShader;
    m_fragmentShader = fragmentShader;
    m_vertexShaderSource.clear();
    m_fragmentShaderSource.clear();
    m_vertexPath.clear();
    m_fragmentPath.clear();
    m_vertexMtime = 0;
    m_fragmentMtime = 0;
    m_vertexIncludeFp.clear();
    m_fragmentIncludeFp.clear();
    m_usingBakedShaders = true;
    m_shaderReady = true;
    m_shaderDirty = false;
    m_shaderError.clear();
    resetAllBindingsAndPipelines();
    return true;
}

bool ShaderPass::setBakedBufferShaders(const QList<QShader>& bufferFragmentShaders)
{
    if (bufferFragmentShaders.isEmpty()) {
        if (!m_usingBakedBufferShaders && m_bufferPaths.isEmpty()) {
            m_shaderError.clear();
            return true;
        }
        m_bufferPaths.clear();
        m_bufferPath.clear();
        invalidateBufferShaders();
        resetBufferTargets();
        m_shaderError.clear();
        return true;
    }
    if (bufferFragmentShaders.size() > kMaxBufferPasses) {
        qCWarning(lcShaderPass) << "setBakedBufferShaders: rejecting list of" << bufferFragmentShaders.size()
                                << "shaders exceeding kMaxBufferPasses (" << kMaxBufferPasses << ")";
        return false;
    }
    for (qsizetype i = 0; i < bufferFragmentShaders.size(); ++i) {
        const QShader& shader = bufferFragmentShaders.at(i);
        if (!shader.isValid() || shader.stage() != QShader::FragmentStage) {
            qCWarning(lcShaderPass) << "setBakedBufferShaders: rejecting invalid or non-fragment QShader at index" << i;
            return false;
        }
    }
    const int count = static_cast<int>(bufferFragmentShaders.size());
    if (m_usingBakedBufferShaders && m_bakedBufferPassCount == count) {
        bool equal = false;
        if (count == 1) {
            equal = m_bufferShaderReady && m_bufferFragmentShader == bufferFragmentShaders.at(0);
        } else if (m_multiBufferShadersReady) {
            equal = true;
            for (int i = 0; i < count; ++i) {
                if (m_multiBufferFragmentShaders[i] != bufferFragmentShaders.at(i)) {
                    equal = false;
                    break;
                }
            }
        }
        if (equal) {
            m_shaderError.clear();
            return true;
        }
    }
    m_bufferPaths.clear();
    m_bufferPath.clear();
    m_bufferFragmentShaderSource.clear();
    m_usingBakedBufferShaders = true;
    m_bakedBufferPassCount = count;
    m_bufferShaderRetries = 0;
    m_multiBufferShaderRetries = 0;
    if (m_bakedBufferPassCount == 1) {
        m_bufferFragmentShader = bufferFragmentShaders.at(0);
        m_bufferShaderReady = true;
        m_bufferShaderDirty = false;
        m_multiBufferShadersReady = false;
        m_multiBufferShaderDirty = false;
        for (int i = 0; i < kMaxBufferPasses; ++i) {
            m_multiBufferFragmentShaders[i] = QShader();
        }
    } else {
        m_bufferFragmentShader = QShader();
        m_bufferShaderReady = false;
        m_bufferShaderDirty = false;
        m_multiBufferShadersReady = true;
        m_multiBufferShaderDirty = false;
        for (int i = 0; i < kMaxBufferPasses; ++i) {
            m_multiBufferFragmentShaders[i] = (i < m_bakedBufferPassCount) ? bufferFragmentShaders.at(i) : QShader();
        }
    }
    m_shaderError.clear();
    resetBufferTargets();
    return true;
}

bool ShaderPass::isShaderReady() const
{
    return m_shaderReady;
}

QString ShaderPass::shaderError() const
{
    return m_shaderError;
}

void ShaderPass::invalidateShader()
{
    m_usingBakedShaders = false;
    m_shaderDirty = true;
}

void ShaderPass::clearBakedShader()
{
    m_usingBakedShaders = false;
    m_vertexShader = QShader();
    m_fragmentShader = QShader();
    m_shaderReady = false;
    m_shaderError.clear();
    // An empty source has nothing to bake — cancel the rebake the source
    // setters just armed, or the next prepare() would report "Vertex or
    // fragment shader source is empty" against a state the item reported
    // deliberately (Error from a failed load, or Null from a cleared source).
    m_shaderDirty = false;
    resetAllBindingsAndPipelines();
}

void ShaderPass::invalidateUniforms()
{
    m_uniformsDirty = true;
    m_timeDirty = true;
    m_timeHiDirty = true;
    m_sceneDataDirty = true;
    // Gated like setAppField0/1, and for the same reason: a profile that does
    // not own the app-field slots must never see them dirty, or its
    // dirtyRegions() could emit a K_APP_FIELDS region past the end of a leaner
    // UBO. No in-tree profile does today (SurfaceUniformProfile ignores the
    // flag outright), so this changes no behavior; it keeps the flag's one
    // stated invariant true at every writer instead of at most of them, which
    // is what a future profile would rely on.
    if (m_uboProfile->hasAppFields()) {
        m_appFieldsDirty = true;
    }
}

// ============================================================================
// Shader Include Paths
// ============================================================================

void ShaderPass::setShaderIncludePaths(const QStringList& paths)
{
    if (m_shaderIncludePaths == paths) {
        return;
    }
    m_shaderIncludePaths = paths;
    // Belt-and-braces, NOT the mechanism that makes a path change take effect.
    // Re-expansion happens in the owning ShaderEffect, which raises its own
    // dirty flag and re-runs loadVertexShader / loadFragmentShader; those
    // setters raise this one themselves. The node's flag only re-bakes the
    // source it already holds, so it cannot re-expand anything on its own.
    // Every caller today sets these paths immediately before such a reload, so
    // this changes nothing for them — it is here so a future caller that sets
    // them WITHOUT a reload still gets a re-bake rather than a silently stale
    // pipeline.
    if (!m_usingBakedShaders) {
        m_shaderDirty = true;
    }
}

void ShaderPass::setParamPreamble(const QString& preamble)
{
    if (m_paramPreamble == preamble) {
        return;
    }
    m_paramPreamble = preamble;
    // The preamble is spliced inside loadFragmentShader and folded into the
    // bake-cache key, so a change must force a reload+rebake — marking dirty
    // alone (without a re-load) would re-bake the already-spliced cached
    // source. Callers must pair this with a reload: every in-tree caller sets
    // the preamble inside the item's own reload block, immediately before
    // loadFragmentShader. Raising this flag alone re-splices the VERTEX source
    // at bake time while the FRAGMENT still carries the preamble spliced at its
    // last load, and stores that mixed pair under a key that folds the NEW
    // preamble, so a later correctly-spliced load takes the poisoned hit.
    if (!m_usingBakedShaders) {
        m_shaderDirty = true;
    }
}

// ============================================================================
// Normalize helpers (static)
// ============================================================================

QString ShaderPass::normalizeWrapMode(const QString& wrap)
{
    if (wrap == QLatin1String("repeat")) {
        return QStringLiteral("repeat");
    }
    if (wrap == QLatin1String("mirror")) {
        return QStringLiteral("mirror");
    }
    return QStringLiteral("clamp");
}

QString ShaderPass::normalizeFilterMode(const QString& filter)
{
    if (filter == QLatin1String("nearest"))
        return QStringLiteral("nearest");
    if (filter == QLatin1String("mipmap"))
        return QStringLiteral("mipmap");
    return QStringLiteral("linear");
}

QRhiSampler::AddressMode ShaderPass::wrapModeToRhiAddress(const QString& wrap)
{
    if (wrap == QLatin1String("repeat")) {
        return QRhiSampler::Repeat;
    }
    if (wrap == QLatin1String("mirror")) {
        return QRhiSampler::Mirror;
    }
    return QRhiSampler::ClampToEdge;
}

} // namespace PhosphorRendering
