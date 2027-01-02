// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorRendering/ShaderNodeLiveness.h>
#include <PhosphorRendering/ShaderPass.h>
#include <PhosphorRendering/phosphorrendering_export.h>

#include <QMatrix4x4>
#include <QMetaObject>
#include <QPointer>
#include <QQuickItem>
#include <QSGRenderNode>
#include <QSGTextureProvider>

#include <atomic>
#include <memory>
#include <mutex>
#include <span>

namespace PhosphorRendering {

/**
 * @brief QSGRenderNode adapter over ShaderPass for Qt Quick scene-graph rendering.
 *
 * Bridges QQuickItem / QQuickWindow lifecycle, thread-safe item invalidation,
 * QSGTextureProvider live texture pulls, and scene-graph viewport/scissor math
 * onto the Quick-free ShaderPass engine.
 *
 * @par Threading contract
 * GUI-thread callers of setters on this node must go through
 * QQuickItem::updatePaintNode() during the scene graph sync phase. The render
 * thread may call setters from prepare() before the frame's bindings are built
 * (for example ZoneShaderNodeRhi::uploadLabelsTexture). Only invalidateItem()
 * is safe to call from the GUI thread outside the sync phase.
 */
class PHOSPHORRENDERING_EXPORT ShaderNodeRhi : public QSGRenderNode
{
public:
    explicit ShaderNodeRhi(QQuickItem* item, std::unique_ptr<PhosphorShaders::IUboProfile> profile = nullptr);
    ~ShaderNodeRhi() override;

    /**
     * @brief Notify the render node that its owning item is being destroyed.
     *
     * Thread-safe: an atomic flag plus m_itemMutex serialize every m_item
     * dereference against item destruction.
     */
    void invalidateItem();

    bool hasValidItem() const
    {
        return m_itemValid.load(std::memory_order_acquire);
    }

    const std::shared_ptr<ShaderNodeLiveness>& liveness() const
    {
        return m_liveness;
    }

    // QSGRenderNode
    QSGRenderNode::StateFlags changedStates() const override;
    QSGRenderNode::RenderingFlags flags() const override;
    QRectF rect() const override;
    void prepare() override;
    void render(const RenderState* state) override;
    void releaseResources() override;
    void preprocess() override;

    /**
     * @brief The rectangle that an item covers in its render target.
     *
     * @param itemToNdc The projection matrix times the matrix of the node.
     * @param itemSize The size of the item in its own coordinates.
     * @param targetSize The size of the render target in pixels.
     * @param yUpInNdc QRhi::isYUpInNDC() of the target.
     * @return The rectangle in target pixels from the top left corner, as
     *         ShaderPass::render() takes it. The edges are on a grid of 1/256
     *         pixel, so that the rounding of the float matrices does not move
     *         an edge at half a pixel to the other side.
     */
    static QRectF rectInTarget(const QMatrix4x4& itemToNdc, const QSizeF& itemSize, const QSize& targetSize,
                               bool yUpInNdc);

    // ── Uniform Extension ──────────────────────────────────────────────
    void setUniformExtension(std::shared_ptr<PhosphorShaders::IUniformExtension> extension);
    std::shared_ptr<PhosphorShaders::IUniformExtension> uniformExtension() const
    {
        return m_pass.uniformExtension();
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
    void setSurfaceFrameTopLeft(float x, float y);
    void setSurfaceFrameSize(float width, float height);

    // ── App Fields (consumer escape hatch in BaseUniforms) ─────────────
    void setAppField0(int value);
    void setAppField1(int value);

    // ── Extra Bindings (consumer-managed texture bindings) ─────────────
    bool setExtraBinding(int binding, QRhiTexture* texture, QRhiSampler* sampler);
    bool removeExtraBinding(int binding);

    // ── Geometry ───────────────────────────────────────────────────────
    /// The size of the item at the sync. The node draws this size, because the
    /// item itself can change while the render thread draws.
    void setItemSize(const QSizeF& size);
    void setGridSubdivisions(int subdivisions);
    static constexpr int kMaxGridSubdivisions = ShaderPass::kMaxGridSubdivisions;

    // ── Textures ───────────────────────────────────────────────────────
    void setAudioSpectrum(const QVector<float>& spectrum);
    void setAudioSpectrumSpan(std::span<const float> spectrum);
    void setUserTexture(int slot, const QImage& image);
    void setUserTextureWrap(int slot, const QString& wrap);
    void setWallpaperTexture(const QImage& image);
    void setUseWallpaper(bool use);
    void setUseDepthBuffer(bool use);

    void setSourceTextureProvider(QSGTextureProvider* provider);
    QSGTextureProvider* sourceTextureProvider() const
    {
        return m_sourceTextureProvider.data();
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
    void setBufferWrap(const QString& wrap);
    void setBufferWraps(const QStringList& wraps);
    void setBufferFilter(const QString& filter);
    void setBufferFilters(const QStringList& filters);

    // ── Shader Loading ─────────────────────────────────────────────────
    bool loadVertexShader(const QString& path);
    bool loadFragmentShader(const QString& path);
    void setVertexShaderSource(const QString& source);
    void setFragmentShaderSource(const QString& source);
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
    static QString normalizeWrapMode(const QString& wrap)
    {
        return ShaderPass::normalizeWrapMode(wrap);
    }
    static QString normalizeFilterMode(const QString& filter)
    {
        return ShaderPass::normalizeFilterMode(filter);
    }
    static QRhiSampler::AddressMode wrapModeToRhiAddress(const QString& wrap)
    {
        return ShaderPass::wrapModeToRhiAddress(wrap);
    }

protected:
    QRhi* safeRhi() const;
    void retractLiveness() noexcept;
    void requestAnotherFrame() const;

    /// The rectangle that render() draws into, in pixels of the current render
    /// target. Empty outside a frame and for an item that is gone.
    QRectF drawRect() const;

    /// Draws into the current render target. render() calls it with the full rectangle of the item as the viewport. The
    /// scissor is the part that the target and the rectangular clips of the scene graph allow, and it can be empty. A
    /// clip that needs the stencil is not in it.
    virtual void draw(const DrawViewport& viewport);

private:
    QQuickItem* m_item = nullptr;
    std::atomic<bool> m_itemValid{true};
    mutable std::mutex m_itemMutex;
    std::shared_ptr<ShaderNodeLiveness> m_liveness = std::make_shared<ShaderNodeLiveness>();

    std::atomic<float> m_cachedWidth{0.0f};
    std::atomic<float> m_cachedHeight{0.0f};

    QPointer<QSGTextureProvider> m_sourceTextureProvider;
    QMetaObject::Connection m_sourceTextureChangedConn;

    // Declared last so ~ShaderPass() runs before m_itemMutex and m_liveness tear down.
    ShaderPass m_pass;
};

} // namespace PhosphorRendering
