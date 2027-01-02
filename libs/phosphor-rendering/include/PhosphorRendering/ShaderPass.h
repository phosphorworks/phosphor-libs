// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorRendering/phosphorrenderingcore_export.h>

#include <PhosphorShaders/BaseUniforms.h>
#include <PhosphorShaders/IUboProfile.h>
#include <PhosphorShaders/IUniformExtension.h>
#include <PhosphorShaders/ShaderBindings.h>
#include <PhosphorShaders/ShaderEntryPoint.h>

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <QVector4D>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

// QRhi: Qt ships the rhi/ headers only in its private include directory, and no public API covers them.
#include <rhi/qrhi.h>

namespace PhosphorRendering {

// Forward declare constants used in member declarations.
constexpr int kMaxBufferPasses = PhosphorShaders::kMaxBufferPasses;
constexpr int kMaxUserTextures = PhosphorShaders::Bindings::kUserTextureCount;
constexpr int kMaxCustomParams = 8;
constexpr int kMaxCustomColors = 16;

// ── Consumer binding range (for setExtraBinding) ────────────────────────
// The binding table is PhosphorShaders::Bindings (ShaderBindings.h), the one
// layout every shader family's shared GLSL header declares and the validator
// reflects baked stages against. Library-managed bindings: 0 (UBO), 2..9
// (multipass buffers), 10 (audio), 11..14 (user textures), 15 (wallpaper /
// backdrop), 16 (depth). Assigning any of those via setExtraBinding() would
// duplicate SRB entries and is rejected at runtime. Binding 1 is the one
// "free-in-the-gap" slot; 17..31 are free as well.
constexpr int kFirstFreeConsumerBinding =
    PhosphorShaders::Bindings::kConsumer; ///< First slot usable via setExtraBinding()
constexpr int kMaxConsumerBinding = PhosphorShaders::Bindings::kMaxBinding;
constexpr int kReservedBindingRangeEnd = PhosphorShaders::Bindings::kReservedEnd; ///< Last library-managed binding

/// First SRB binding for the user-texture slots (slot 0 -> binding 11).
constexpr int kUserTextureBaseBinding = PhosphorShaders::Bindings::kUserTextureBase;

/// @return true if @p binding is usable by consumers via setExtraBinding().
constexpr bool isConsumerBinding(int binding) noexcept
{
    return PhosphorShaders::Bindings::isConsumerBinding(binding);
}

/**
 * @brief Explicit viewport and scissor rectangle for ShaderPass::render().
 *
 * Coordinates are in bottom-left Y-up framebuffer pixels, matching QRhiViewport
 * and QRhiScissor conventions directly.
 */
struct DrawViewport
{
    QRect viewport;
    QRect scissor;

    /**
     * @brief The viewport of @p rect, with the scissor held inside the output.
     *
     * @p rect is in top-left Y-down framebuffer pixels of an output of
     * @p outputSize. The scissor is empty when nothing of @p rect is inside.
     */
    static DrawViewport fromTopLeftRect(const QRectF& rect, const QSize& outputSize)
    {
        const int left = qRound(rect.left());
        const int top = qRound(rect.top());
        const int width = qRound(rect.right()) - left;
        const int height = qRound(rect.bottom()) - top;
        if (width <= 0 || height <= 0) {
            return {};
        }
        const QRect viewport(left, outputSize.height() - top - height, width, height);
        return {viewport, viewport & QRect(QPoint(0, 0), outputSize)};
    }
};

/**
 * @brief Quick-free QRhi fullscreen-quad shader pass engine.
 *
 * Manages a Shadertoy-compatible UBO (a pluggable IUboProfile, BaseUniforms by
 * default), optional IUniformExtension tail, multipass buffer targets (1-8
 * passes or single-pass ping-pong feedback), optional depth attachment, audio
 * spectrum / user / wallpaper textures, external slot-0 source texture
 * override, tessellated image-pass grid mesh, and runtime GLSL->SPIR-V baking.
 *
 * Has no Qt Quick dependency and no internal mutexes. Callers drive prepare()
 * and render() on their rendering thread with an explicit QRhi,
 * QRhiCommandBuffer, and QRhiRenderTarget. ShaderNodeRhi adapts this class to
 * QSGRenderNode.
 *
 * @par Extra binding lifetime (CRITICAL)
 * The consumer-owned QRhiTexture/QRhiSampler pointers passed to
 * setExtraBinding(), setExternalSourceTexture(), setExternalUserTexture(), and
 * setExternalBackdropTexture() are stored as raw pointers and re-bound until
 * removed or cleared. ALWAYS remove or clear those bindings before destroying
 * the underlying RHI objects.
 */
class PHOSPHORRENDERINGCORE_EXPORT ShaderPass
{
public:
    enum class BlendMode {
        PremultipliedAlpha,
        OpaqueReplace
    };

    explicit ShaderPass(std::unique_ptr<PhosphorShaders::IUboProfile> profile = nullptr);
    ~ShaderPass();

    ShaderPass(const ShaderPass&) = delete;
    ShaderPass& operator=(const ShaderPass&) = delete;
    ShaderPass(ShaderPass&&) = delete;
    ShaderPass& operator=(ShaderPass&&) = delete;

    /**
     * @brief Register a callback invoked when prepare() or
     *        setSourceTextureOverride(false) leaves retry or republish work
     *        pending for a subsequent frame.
     */
    void setRequestFrameCallback(std::function<void()> callback);

    /**
     * @brief Prepare GPU resources, bake shaders, upload dirty textures/UBOs,
     *        and record any multipass buffer render passes.
     *
     * Must be called outside an active render pass on @p cb (before
     * cb->beginPass(rt, ...)).
     *
     * @param rhi     Active QRhi instance
     * @param cb      Current frame command buffer
     * @param rt      Target QRhiRenderTarget the image pass will draw into
     * @param rect    Logical or pixel bounds of the pass (used for logging and
     *                as fallback resolution when setResolution() was not called)
     * @param opacity Host/inherited opacity factor multiplied with surfaceOpacity
     */
    void prepare(QRhi* rhi, QRhiCommandBuffer* cb, QRhiRenderTarget* rt, const QRectF& rect, float opacity = 1.0f);

    /**
     * @brief Record the image-pass draw into an already-open render pass.
     *
     * @p rect is in top-left Y-down framebuffer pixels relative to @p rt. It is
     * converted to QRhiViewport (bottom-left Y-up) and its scissor is clamped
     * to rt->pixelSize(). Skips the draw when clipped empty or not ready.
     */
    void render(QRhiCommandBuffer* cb, QRhiRenderTarget* rt, const QRectF& rect);

    /**
     * @brief Record the image-pass draw with explicit bottom-left Y-up
     *        viewport and scissor rectangles.
     */
    void render(QRhiCommandBuffer* cb, QRhiRenderTarget* rt, const DrawViewport& vp);

    /**
     * @brief Release all owned QRhi resources and reset transient latches.
     */
    void releaseResources();

    /**
     * @brief True when the image-pass shader, pipeline, and SRB are ready to draw.
     */
    bool isReadyToRender() const;

    // ── Uniform Extension ──────────────────────────────────────────────
    void setUniformExtension(std::shared_ptr<PhosphorShaders::IUniformExtension> extension);
    std::shared_ptr<PhosphorShaders::IUniformExtension> uniformExtension() const
    {
        return m_uniformExtension;
    }

    // ── Timing ─────────────────────────────────────────────────────────
    void setTime(double time);
    void setTimeDelta(float delta);
    void setFrame(int frame);
    void setResolution(float width, float height);
    void setMousePosition(const QPointF& pos);
    void setIsReversed(bool reverse);
    void setLegSeed(float seed);

    // ── Custom Parameters (indexed API) ────────────────────────────────
    void setCustomParams(int index, const QVector4D& params);
    void setCustomColor(int index, const QColor& color);

    // ── Surface-only state ─────────────────────────────────────────────
    void setSurfaceOpacity(float opacity);
    void setSurfaceScale(float scale);
    void setSurfaceFocused(bool focused);
    void setSurfaceSize(float width, float height);
    void setBackdropRect(float x, float y, float w, float h);
    /// What the target holds, for a surface pack. @p isLinear is true for the linear scene of an HDR output, whose
    /// primaries @p fromSrgb (a std140 mat3) makes from linear sRGB. @p peak is the brightest white of the output
    /// relative to SDR white.
    void setOutputColor(bool isLinear, float peak, const std::array<float, 12>& fromSrgb);
    void setSurfaceFrameTopLeft(float x, float y);
    void setSurfaceFrameSize(float width, float height);

    // ── App Fields (consumer escape hatch in BaseUniforms) ─────────────
    void setAppField0(int value);
    void setAppField1(int value);

    // ── Extra Bindings (consumer-managed texture bindings) ─────────────
    bool setExtraBinding(int binding, QRhiTexture* texture, QRhiSampler* sampler);
    bool removeExtraBinding(int binding);

    // ── Geometry ───────────────────────────────────────────────────────
    void setGridSubdivisions(int subdivisions);
    static constexpr int kMaxGridSubdivisions = 255;

    // ── Textures ───────────────────────────────────────────────────────
    void setAudioSpectrum(const QVector<float>& spectrum);
    void setAudioSpectrumSpan(std::span<const float> spectrum);
    void setUserTexture(int slot, const QImage& image);
    /// @return true if the normalized wrap mode changed.
    bool setUserTextureWrap(int slot, const QString& wrap);
    void setWallpaperTexture(const QImage& image);
    /// @return true if the setting changed.
    bool setUseWallpaper(bool use);
    /// @return true if the setting changed.
    bool setUseDepthBuffer(bool use);

    // ── External source texture override (slot 0 / binding 11) ─────────
    /**
     * @brief Enable or disable the external texture override for slot 0
     *        (binding 11 / `uTexture0`).
     *
     * When active, binding 11 samples the texture supplied to
     * setExternalSourceTexture() instead of the QImage uploaded via
     * setUserTexture(0, ...), falling back to a 1x1 transparent texture when
     * the external texture is null or belongs to a foreign QRhi.
     *
     * A false-to-false call is a no-op. Otherwise clears the cached source
     * texture pointer and resets bindings and pipelines so switching between
     * two external sources rebuilds cleanly.
     */
    void setSourceTextureOverride(bool active);
    bool hasSourceTextureOverride() const
    {
        return m_sourceTextureOverride;
    }

    /**
     * @brief Update the live external QRhiTexture* for slot 0 when
     *        setSourceTextureOverride(true) is active.
     *
     * Non-owning. The texture must stay alive through the subsequent prepare()
     * and render() calls. When the pointer changes away from a previously bound
     * texture, the cached pointer and bindings reset immediately so the caller
     * may destroy the old texture right after calling this method.
     */
    void setExternalSourceTexture(QRhiTexture* texture);

    // ── External user textures (slots 0..3 / bindings 11..14) ──────────
    /**
     * @brief Bind a caller-owned QRhiTexture* directly to user texture @p slot
     *        (0..3, bindings 11..14) without a QImage upload.
     *
     * Non-owning. When @p sampler is null, the pass uses the slot's own
     * wrap-configured sampler. Passing a null texture (or one from a foreign
     * QRhi) binds the 1x1 transparent fallback rather than unmasking a QImage.
     * On slot 0, setSourceTextureOverride(true) takes precedence if active.
     * Changing away from a previously bound texture or sampler resets bindings
     * immediately so the caller can destroy the old RHI object right away.
     */
    void setExternalUserTexture(int slot, QRhiTexture* texture, QRhiSampler* sampler = nullptr);
    void clearExternalUserTexture(int slot);
    bool hasExternalUserTexture(int slot) const;

    // ── External backdrop texture (binding 15 / uBackdrop / uWallpaper) ─
    /**
     * @brief Bind a caller-owned QRhiTexture* directly to binding 15 without a
     *        QImage upload.
     *
     * Non-owning. When @p sampler is null, the pass uses the internal linear
     * ClampToEdge sampler. Drives uHasBackdrop (1.0 when live, 0.0 when null
     * or from a foreign QRhi). Changing away from a previously bound texture or
     * sampler resets bindings immediately so the caller can destroy the old
     * RHI object right away.
     */
    void setExternalBackdropTexture(QRhiTexture* texture, QRhiSampler* sampler = nullptr);
    void clearExternalBackdropTexture();
    bool hasExternalBackdropTexture() const
    {
        return m_externalBackdropActive;
    }

    // ── Pipeline Blend Mode ────────────────────────────────────────────
    /**
     * @brief Configure the image-pass color blend mode.
     *
     * Defaults to BlendMode::PremultipliedAlpha. Buffer passes always disable
     * blending.
     */
    void setBlendMode(BlendMode mode);
    BlendMode blendMode() const
    {
        return m_blendMode;
    }

    // ── Multi-pass Buffers ─────────────────────────────────────────────
    void setBufferShaderPath(const QString& path);
    void setBufferShaderPaths(const QStringList& paths);
    void invalidateBufferShaders();
    void setBufferFeedback(bool enable);
    void setBufferScale(qreal scale);
    void setBufferScales(const QList<qreal>& scales);
    void setBufferScales(const QVariantList& scales);
    void setHalfFloatBuffers(bool enable);
    /**
     * @brief Override the buffer render-target texture format.
     *
     * Takes precedence over setHalfFloatBuffers() until you call
     * clearBufferTextureFormat(). Falls back to QRhiTexture::RGBA8 when the
     * active backend does not support the requested format as a render target.
     */
    void setBufferTextureFormat(QRhiTexture::Format format);
    void clearBufferTextureFormat();
    std::optional<QRhiTexture::Format> bufferTextureFormat() const
    {
        return m_bufferTextureFormatOverride;
    }
    /// @return true if the normalized wrap mode changed.
    bool setBufferWrap(const QString& wrap);
    /// @return true if any slot's normalized wrap mode changed.
    bool setBufferWraps(const QStringList& wraps);
    /// @return true if the normalized filter mode changed.
    bool setBufferFilter(const QString& filter);
    /// @return true if any slot's normalized filter mode changed.
    bool setBufferFilters(const QStringList& filters);

    // ── Shader Loading ─────────────────────────────────────────────────
    bool loadVertexShader(const QString& path);
    bool loadFragmentShader(const QString& path);
    void setVertexShaderSource(const QString& source);
    void setFragmentShaderSource(const QString& source);
    /**
     * @brief Install prebaked vertex and fragment shaders directly, bypassing
     *        ShaderCompiler::compile() during prepare().
     *
     * Returns false without changing state if either shader is invalid or has
     * the wrong stage.
     */
    bool setBakedShaders(const QShader& vertexShader, const QShader& fragmentShader);
    /**
     * @brief Install prebaked buffer-pass fragment shaders directly, bypassing
     *        disk reads and ShaderCompiler::compile() during prepare().
     *
     * An empty list disables multipass buffers and returns true. Returns false
     * without changing state if the list exceeds kMaxBufferPasses or contains
     * an invalid or non-fragment shader.
     */
    bool setBakedBufferShaders(const QList<QShader>& bufferFragmentShaders);
    bool isShaderReady() const;
    QString shaderError() const;
    void invalidateShader();
    void clearBakedShader();
    void invalidateUniforms();

    // ── Include Paths / Preamble / Entry Scaffold ──────────────────────
    void setShaderIncludePaths(const QStringList& paths);
    void setParamPreamble(const QString& preamble);
    void setEntryScaffold(const QString& prologue, const QList<PhosphorShaders::EntryCandidate>& candidates);

    // ── Normalization helpers (static, thread-safe) ────────────────────
    static QString normalizeWrapMode(const QString& wrap);
    static QString normalizeFilterMode(const QString& filter);
    static QRhiSampler::AddressMode wrapModeToRhiAddress(const QString& wrap);

private:
    void requestAnotherFrame() const;
    bool ensurePipeline(QRhi* rhi, QRhiRenderTarget* rt);
    bool ensureBufferPipeline(QRhi* rhi);
    bool ensureBufferTarget(QRhi* rhi);
    bool ensureDummyChannelResources(QRhi* rhi);
    void uploadDummyChannelTexture(QRhi* rhi, QRhiCommandBuffer* cb);
    bool ensureBufferSampler(QRhi* rhi, int index);
    void resetBufferTargets();
    void syncBaseUniforms(QRhi* rhi, QRhiRenderTarget* rt);
    static bool renderingIntoTexture(QRhiRenderTarget* rt);
    void uploadDirtyTextures(QRhi* rhi, QRhiCommandBuffer* cb, QRhiRenderTarget* rt);
    void uploadExtensionToUbo(QRhiResourceUpdateBatch* batch);
    void releaseRhiResources();
    void appendUserTextureBindings(QVector<QRhiShaderResourceBinding>& bindings) const;
    int bufferPassCount() const
    {
        return m_usingBakedBufferShaders
            ? m_bakedBufferPassCount
            : static_cast<int>(qMin(m_bufferPaths.size(), static_cast<qsizetype>(kMaxBufferPasses)));
    }
    bool isMultiBufferMode() const
    {
        return bufferPassCount() > 1;
    }
    bool externalBackdropLive() const
    {
        return m_externalBackdropActive && m_lastExternalBackdropTexture
            && (m_lastExternalBackdropSampler || m_wallpaperSampler);
    }
    bool wallpaperBindingLive() const
    {
        if (m_externalBackdropActive) {
            return externalBackdropLive();
        }
        return m_useWallpaper && m_wallpaperTexture && m_wallpaperSampler && !m_wallpaperImage.isNull();
    }
    void appendWallpaperBinding(QVector<QRhiShaderResourceBinding>& bindings) const;
    enum class DepthAccess {
        Sampled,
        WrittenThisPass
    };
    void appendDepthBinding(QVector<QRhiShaderResourceBinding>& bindings, DepthAccess access) const;
    void appendExtraBindings(QVector<QRhiShaderResourceBinding>& bindings) const;
    void appendAudioBinding(QVector<QRhiShaderResourceBinding>& bindings) const;
    void appendUboAndExtraBindings(QVector<QRhiShaderResourceBinding>& bindings) const;
    void appendCommonTrailerBindings(QVector<QRhiShaderResourceBinding>& bindings, DepthAccess depthAccess) const;
    void resetAllBindingsAndPipelines();
    void bakeBufferShaders();
    QString loadAndExpandShader(const QString& path, QString* outError);
    QString loadAndExpandShaderTracked(const QString& path, QStringList* outIncludedPaths, QString* outError);
    bool gridActive() const
    {
        return m_gridSubdivisions > 0 && !m_gridBuffersFailed;
    }
    void requestDepthCreateRetry();
    void clearDepthCreateFailure();
    void requestDummyCreateRetry();

    std::function<void()> m_requestFrameCallback;

    // ── Uniform Extension ──────────────────────────────────────────────
    std::shared_ptr<PhosphorShaders::IUniformExtension> m_uniformExtension;
    QByteArray m_extensionStaging;

    // ── Shader Include Paths / Preamble / Entry Scaffold ───────────────
    QStringList m_shaderIncludePaths;
    QString m_paramPreamble;
    QString m_entryPrologue;
    QList<PhosphorShaders::EntryCandidate> m_entryCandidates;

    // ── RHI Core Resources ─────────────────────────────────────────────
    std::unique_ptr<QRhiBuffer> m_vbo;
    std::unique_ptr<QRhiBuffer> m_gridVbo;
    std::unique_ptr<QRhiBuffer> m_gridIbo;
    int m_gridSubdivisions = 0;
    int m_gridIndexCount = 0;
    bool m_gridUploaded = false;
    bool m_gridBuffersFailed = false;
    std::unique_ptr<QRhiBuffer> m_ubo;
    std::unique_ptr<QRhiShaderResourceBindings> m_srb;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
    QShader m_vertexShader;
    QShader m_fragmentShader;
    bool m_usingBakedShaders = false;
    BlendMode m_blendMode = BlendMode::PremultipliedAlpha;
    QVector<quint32> m_renderPassFormat;

    // ── Multi-pass Buffers ─────────────────────────────────────────────
    QString m_bufferPath;
    QStringList m_bufferPaths;
    bool m_usingBakedBufferShaders = false;
    int m_bakedBufferPassCount = 0;
    bool m_bufferFeedback = false;
    qreal m_bufferScale = 1.0;
    std::array<qreal, kMaxBufferPasses> m_bufferScales = []() {
        std::array<qreal, kMaxBufferPasses> a;
        a.fill(1.0);
        return a;
    }();
    bool m_halfFloatBuffers = true;
    std::optional<QRhiTexture::Format> m_bufferTextureFormatOverride;
    bool m_bufferFormatUnsupportedWarned = false;
    std::array<QString, kMaxBufferPasses> m_bufferWraps = []() {
        std::array<QString, kMaxBufferPasses> a;
        a.fill(QStringLiteral("clamp"));
        return a;
    }();
    QString m_bufferWrapDefault = QStringLiteral("clamp");
    std::array<QString, kMaxBufferPasses> m_bufferFilters = []() {
        std::array<QString, kMaxBufferPasses> a;
        a.fill(QStringLiteral("linear"));
        return a;
    }();
    QString m_bufferFilterDefault = QStringLiteral("linear");
    QString m_bufferFragmentShaderSource;
    QShader m_bufferFragmentShader;
    bool m_bufferShaderReady = false;
    bool m_bufferShaderDirty = true;
    int m_bufferShaderRetries = 0;
    std::unique_ptr<QRhiTexture> m_bufferTexture;
    std::unique_ptr<QRhiRenderPassDescriptor> m_bufferRenderPassDescriptor;
    std::unique_ptr<QRhiTextureRenderTarget> m_bufferRenderTarget;
    std::array<std::unique_ptr<QRhiSampler>, kMaxBufferPasses> m_bufferSamplers;
    std::unique_ptr<QRhiShaderResourceBindings> m_bufferSrb;
    std::unique_ptr<QRhiGraphicsPipeline> m_bufferPipeline;
    QVector<quint32> m_bufferRenderPassFormat;
    std::unique_ptr<QRhiTexture> m_bufferTextureB;
    std::unique_ptr<QRhiRenderPassDescriptor> m_bufferRenderPassDescriptorB;
    std::unique_ptr<QRhiTextureRenderTarget> m_bufferRenderTargetB;
    std::unique_ptr<QRhiShaderResourceBindings> m_bufferSrbB;
    std::unique_ptr<QRhiShaderResourceBindings> m_srbB;
    bool m_bufferFeedbackCleared = false;

    std::array<std::unique_ptr<QRhiTexture>, kMaxBufferPasses> m_multiBufferTextures = {};
    std::array<std::unique_ptr<QRhiTextureRenderTarget>, kMaxBufferPasses> m_multiBufferRenderTargets = {};
    std::array<std::unique_ptr<QRhiRenderPassDescriptor>, kMaxBufferPasses> m_multiBufferRenderPassDescriptors = {};
    std::array<std::unique_ptr<QRhiGraphicsPipeline>, kMaxBufferPasses> m_multiBufferPipelines = {};
    std::array<std::unique_ptr<QRhiShaderResourceBindings>, kMaxBufferPasses> m_multiBufferSrbs = {};
    std::array<QShader, kMaxBufferPasses> m_multiBufferFragmentShaders = {};
    bool m_multiBufferShadersReady = false;
    bool m_multiBufferShaderDirty = true;
    int m_multiBufferShaderRetries = 0;
    std::unique_ptr<QRhiTexture> m_dummyChannelTexture;
    std::unique_ptr<QRhiSampler> m_dummyChannelSampler;
    bool m_dummyChannelTextureNeedsUpload = false;

    // ── Shader Sources & Dirty State ───────────────────────────────────
    QString m_vertexShaderSource;
    QString m_fragmentShaderSource;
    QString m_vertexPath;
    QString m_fragmentPath;
    qint64 m_vertexMtime = 0;
    qint64 m_fragmentMtime = 0;
    QByteArray m_vertexIncludeFp;
    QByteArray m_fragmentIncludeFp;
    QString m_shaderError;
    bool m_initialized = false;
    bool m_vboUploaded = false;
    bool m_shaderReady = false;
    bool m_shaderDirty = true;
    bool m_uniformsDirty = true;
    bool m_timeDirty = true;
    bool m_timeHiDirty = true;
    bool m_sceneDataDirty = true;
    bool m_appFieldsDirty = false;
    bool m_didFullUploadOnce = false;
    std::optional<bool> m_lastTargetWasTexture;

    // ── UBO Profile & Frame Uniforms ───────────────────────────────────
    std::unique_ptr<PhosphorShaders::IUboProfile> m_uboProfile;
    int m_appField0 = 0;
    int m_appField1 = 0;
    double m_time = 0.0;
    float m_timeDelta = 0.0f;
    int m_frame = 0;
    bool m_isReversed = false;
    float m_legSeed = 0.0f;
    float m_timeHi = 0.0f;
    float m_width = 0.0f;
    float m_height = 0.0f;
    bool m_resolutionExplicit = false;
    QPointF m_mousePosition;

    // ── Surface-only state ─────────────────────────────────────────────
    float m_surfaceOpacity = 1.0f;
    float m_inheritedOpacity = 1.0f;
    float m_surfaceScale = 1.0f;
    bool m_surfaceFocused = false;
    float m_surfaceSize[2] = {0.0f, 0.0f};
    float m_backdropRect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    std::array<float, 2> m_outputInfo{}; ///< See PhosphorShaders::UboFrameState::outputInfo
    std::array<float, 12> m_outputColorMatrix{};
    float m_surfaceFrameTopLeft[2] = {0.0f, 0.0f};
    float m_surfaceFrameSize[2] = {0.0f, 0.0f};

    // ── Custom Parameters ──────────────────────────────────────────────
    std::array<QVector4D, kMaxCustomParams> m_customParams = []() {
        std::array<QVector4D, kMaxCustomParams> a;
        a.fill(QVector4D(-1.0f, -1.0f, -1.0f, -1.0f));
        return a;
    }();
    std::array<QColor, kMaxCustomColors> m_customColors = []() {
        std::array<QColor, kMaxCustomColors> a;
        a.fill(QColor(Qt::white));
        return a;
    }();

    // ── Extra Bindings (consumer-managed) ──────────────────────────────
    struct ExtraBinding
    {
        QRhiTexture* texture = nullptr;
        QRhiSampler* sampler = nullptr;
    };
    static_assert(kMaxConsumerBinding >= 0 && kMaxConsumerBinding < 32,
                  "m_extraBindingsMask assumes bindings fit in a 32-bit mask");
    std::array<ExtraBinding, static_cast<std::size_t>(kMaxConsumerBinding + 1)> m_extraBindings = {};
    uint32_t m_extraBindingsMask = 0;

    // ── 1x1 Transparent Fallback ───────────────────────────────────────
    QImage m_transparentFallbackImage;

    // ── Audio spectrum texture (binding 10) ────────────────────────────
    QVector<float> m_audioSpectrum;
    QImage m_audioUploadImage;
    std::unique_ptr<QRhiTexture> m_audioSpectrumTexture;
    std::unique_ptr<QRhiSampler> m_audioSpectrumSampler;
    bool m_audioSpectrumDirty = false;

    // ── User texture slots (bindings 11-14) ────────────────────────────
    std::array<QImage, kMaxUserTextures> m_userTextureImages;
    std::array<std::unique_ptr<QRhiTexture>, kMaxUserTextures> m_userTextures;
    std::array<std::unique_ptr<QRhiSampler>, kMaxUserTextures> m_userTextureSamplers;
    std::array<QString, kMaxUserTextures> m_userTextureWraps = []() {
        std::array<QString, kMaxUserTextures> a;
        a.fill(QStringLiteral("clamp"));
        return a;
    }();
    std::array<bool, kMaxUserTextures> m_userTextureDirty = {};
    std::array<bool, kMaxUserTextures> m_userTextureSamplerWarned = {};
    std::array<bool, kMaxUserTextures> m_externalUserTextureActive = {};
    std::array<QRhiTexture*, kMaxUserTextures> m_pendingExternalUserTextures = {};
    std::array<QRhiSampler*, kMaxUserTextures> m_pendingExternalUserSamplers = {};
    std::array<QRhiTexture*, kMaxUserTextures> m_lastExternalUserTextures = {};
    std::array<QRhiSampler*, kMaxUserTextures> m_lastExternalUserSamplers = {};
    std::array<bool, kMaxUserTextures> m_warnedExternalUserForeignRhi = {};

    // ── External source texture override (slot 0 / binding 11) ─────────
    bool m_sourceTextureOverride = false;
    QRhiTexture* m_pendingSourceTexture = nullptr;
    std::unique_ptr<QRhiSampler> m_sourceSampler;
    QRhiTexture* m_lastSourceRhiTexture = nullptr;
    bool m_sourceSamplerFailed = false;
    bool m_warnedForeignRhi = false;
    mutable bool m_warnedWallpaperBindingOmitted = false;
    mutable bool m_warnedDepthBindingOmitted = false;
    bool m_warnedAudioTruncated = false;
    bool m_warnedAudioCreateFailed = false;
    bool m_dummyChannelWarned = false;
    bool m_halfFloatUnsupportedWarned = false;
    bool m_bufferTargetCreateWarned = false;
    std::unique_ptr<QRhiTexture> m_transparentFallbackTexture;
    bool m_transparentFallbackWarned = false;
    bool m_transparentFallbackTextureNeedsUpload = false;

    // ── Depth buffer (binding 16) ──────────────────────────────────────
    bool m_useDepthBuffer = false;
    bool m_depthMultiBufferWarned = false;
    bool m_depthScalesWarned = false;
    std::unique_ptr<QRhiTexture> m_depthTexture;
    std::unique_ptr<QRhiSampler> m_depthSampler;

    // ── Desktop wallpaper / external backdrop texture (binding 15) ─────
    bool m_useWallpaper = false;
    QImage m_wallpaperImage;
    std::unique_ptr<QRhiTexture> m_wallpaperTexture;
    std::unique_ptr<QRhiSampler> m_wallpaperSampler;
    bool m_wallpaperDirty = false;
    bool m_externalBackdropActive = false;
    QRhiTexture* m_pendingExternalBackdropTexture = nullptr;
    QRhiSampler* m_pendingExternalBackdropSampler = nullptr;
    QRhiTexture* m_lastExternalBackdropTexture = nullptr;
    QRhiSampler* m_lastExternalBackdropSampler = nullptr;
    bool m_warnedExternalBackdropForeignRhi = false;

    // ── Diagnostic latches & retry counters ────────────────────────────
    bool m_bufferSamplerCreateWarned = false;
    int m_depthCreateRetries = 0;
    bool m_depthCreateWarned = false;
    QSize m_depthCreateFailedSize;
    bool m_warnedWallpaperCreateFailed = false;
    std::array<bool, kMaxUserTextures> m_userTextureCreateWarned = {};
    bool m_mipmapFallbackWarned = false;
    int m_dummyCreateRetries = 0;
    std::array<bool, kMaxUserTextures> m_userTextureClampWarned = {};
};

/** Result of warmShaderBakeCacheForPaths for reporting to UI. */
struct WarmShaderBakeResult
{
    bool success = false;
    QString errorMessage;
};

/**
 * Pre-load cache warming: load, bake, and insert shaders for the given paths
 * into the shared bake cache. Safe to call from any thread.
 */
PHOSPHORRENDERINGCORE_EXPORT WarmShaderBakeResult warmShaderBakeCacheForPaths(
    const QString& vertexPath, const QString& fragmentPath, const QStringList& includePaths = {},
    const QString& paramPreamble = {}, const QString& entryPrologue = {},
    const QList<PhosphorShaders::EntryCandidate>& entryCandidates = {});

} // namespace PhosphorRendering
