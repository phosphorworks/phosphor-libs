// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "internal.h"

#include <QQuickWindow>

#include <cmath>

namespace PhosphorRendering {

Q_LOGGING_CATEGORY(lcShaderNode, "phosphorrendering.shadernode")

ShaderNodeRhi::ShaderNodeRhi(QQuickItem* item, std::unique_ptr<PhosphorShaders::IUboProfile> profile)
    : m_item(item)
    , m_pass(std::move(profile))
{
    Q_ASSERT(item != nullptr);
    if (item == nullptr) {
        qCWarning(lcShaderNode) << "ShaderNodeRhi constructed with a null item. This node will never paint";
    }
    m_pass.setRequestFrameCallback([this]() {
        requestAnotherFrame();
    });
    m_liveness->node = this;
    setFlag(QSGNode::UsePreprocess, true);
}

void ShaderNodeRhi::retractLiveness() noexcept
{
    const std::lock_guard<std::mutex> livenessLock(m_liveness->mutex);
    m_liveness->node = nullptr;
}

ShaderNodeRhi::~ShaderNodeRhi()
{
    retractLiveness();
    QObject::disconnect(m_sourceTextureChangedConn);
    m_pass.setRequestFrameCallback({});
}

void ShaderNodeRhi::invalidateItem()
{
    std::lock_guard<std::mutex> guard(m_itemMutex);
    m_itemValid.store(false, std::memory_order_release);
    m_item = nullptr;
}

QRhi* ShaderNodeRhi::safeRhi() const
{
    std::lock_guard<std::mutex> guard(m_itemMutex);
    return (m_itemValid.load(std::memory_order_acquire) && m_item && m_item->window()) ? m_item->window()->rhi()
                                                                                       : nullptr;
}

void ShaderNodeRhi::requestAnotherFrame() const
{
    std::lock_guard<std::mutex> guard(m_itemMutex);
    if (m_itemValid.load(std::memory_order_acquire) && m_item && m_item->window()) {
        m_item->window()->update();
    }
}

void ShaderNodeRhi::preprocess()
{
    if (QSGTextureProvider* provider = m_sourceTextureProvider.data()) {
        if (auto* dynamicTex = qobject_cast<QSGDynamicTexture*>(provider->texture())) {
            dynamicTex->updateTexture();
        }
    }
}

QSGRenderNode::StateFlags ShaderNodeRhi::changedStates() const
{
    return QSGRenderNode::ViewportState | QSGRenderNode::ScissorState;
}

QSGRenderNode::RenderingFlags ShaderNodeRhi::flags() const
{
    return QSGRenderNode::BoundedRectRendering | QSGRenderNode::NoExternalRendering;
}

QRectF ShaderNodeRhi::rect() const
{
    if (!m_itemValid.load(std::memory_order_acquire)) {
        return QRectF();
    }
    const float w = m_cachedWidth.load(std::memory_order_acquire);
    const float h = m_cachedHeight.load(std::memory_order_acquire);
    return QRectF(0, 0, w, h);
}

void ShaderNodeRhi::prepare()
{
    QRhi* rhi = nullptr;
    {
        std::lock_guard<std::mutex> guard(m_itemMutex);
        if (!m_itemValid.load(std::memory_order_acquire) || !m_item || !m_item->window()) {
            qCDebug(lcShaderNode) << "prepare(): bail, itemValid:" << m_itemValid.load()
                                  << "item:" << (m_item != nullptr) << "window:" << (m_item && m_item->window());
            return;
        }
        QQuickWindow* win = m_item->window();
        rhi = win->rhi();
    }
    if (!rhi) {
        qCDebug(lcShaderNode) << "prepare(): bail, rhi is null";
        return;
    }
    QRhiCommandBuffer* cb = commandBuffer();
    QRhiRenderTarget* rt = renderTarget();
    if (!cb || !rt) {
        qCDebug(lcShaderNode) << "prepare(): bail, cb:" << (cb != nullptr) << "rt:" << (rt != nullptr);
        return;
    }

    if (m_sourceTextureProvider) {
        QSGTexture* sgTex = m_sourceTextureProvider->texture();
        m_pass.setExternalSourceTexture(sgTex ? sgTex->rhiTexture() : nullptr);
    } else if (m_pass.hasSourceTextureOverride()) {
        // Provider was destroyed asynchronously while still attached: clear
        // the override so slot 0 falls back to the QImage/dummy path cleanly.
        m_pass.setSourceTextureOverride(false);
    }

    m_pass.prepare(rhi, cb, rt, rect(), static_cast<float>(inheritedOpacity()));
}

QRectF ShaderNodeRhi::rectInTarget(const QMatrix4x4& itemToNdc, const QSizeF& itemSize, const QSize& targetSize,
                                   bool yUpInNdc)
{
    const QRectF ndc = itemToNdc.mapRect(QRectF(QPointF(0, 0), itemSize));
    const qreal halfWidth = targetSize.width() / 2.0;
    const qreal halfHeight = targetSize.height() / 2.0;
    const qreal top = yUpInNdc ? 1.0 - ndc.bottom() : 1.0 + ndc.top();
    const qreal bottom = yUpInNdc ? 1.0 - ndc.top() : 1.0 + ndc.bottom();
    const auto snap = [](qreal edge) {
        constexpr qreal kStepsPerPixel = 256.0;
        return std::round(edge * kStepsPerPixel) / kStepsPerPixel;
    };
    return QRectF(QPointF(snap((1.0 + ndc.left()) * halfWidth), snap(top * halfHeight)),
                  QPointF(snap((1.0 + ndc.right()) * halfWidth), snap(bottom * halfHeight)));
}

QRectF ShaderNodeRhi::drawRect() const
{
    const QRhiRenderTarget* const rt = renderTarget();
    const QMatrix4x4* const projection = projectionMatrix();
    const QMatrix4x4* const modelView = matrix();
    const QSizeF itemSize = rect().size();
    if (!rt || !projection || !modelView || itemSize.isEmpty()) {
        return {};
    }
    // The target is the window or a layer, and the item can cover a part of
    // either. Only the matrices of the scene graph know where that part is.
    return rectInTarget(*projection * *modelView, itemSize, rt->pixelSize(), rt->rhi()->isYUpInNDC());
}

void ShaderNodeRhi::render(const RenderState* state)
{
    QRhiRenderTarget* const rt = renderTarget();
    if (!rt) {
        return;
    }
    DrawViewport vp = DrawViewport::fromTopLeftRect(drawRect(), rt->pixelSize());
    // The scissor of this node replaces the one that the scene graph set for a rectangular clip, so keep to both.
    // Each is in bottom-left Y-up framebuffer pixels. A clip that needs the stencil, such as a rotated one, has no
    // effect here.
    if (state && state->scissorEnabled()) {
        vp.scissor &= state->scissorRect();
    }
    draw(vp);
}

void ShaderNodeRhi::draw(const DrawViewport& viewport)
{
    if (m_pass.isReadyToRender()) {
        m_pass.render(commandBuffer(), renderTarget(), viewport);
    }
}

void ShaderNodeRhi::releaseResources()
{
    qCInfo(lcShaderNode) << "ShaderNodeRhi::releaseResources() called, releasing all RHI resources";
    m_pass.releaseResources();
}

// ── Delegating setters ─────────────────────────────────────────────────

void ShaderNodeRhi::setUniformExtension(std::shared_ptr<PhosphorShaders::IUniformExtension> extension)
{
    m_pass.setUniformExtension(std::move(extension));
}

void ShaderNodeRhi::setItemSize(const QSizeF& size)
{
    m_cachedWidth.store(static_cast<float>(size.width()), std::memory_order_release);
    m_cachedHeight.store(static_cast<float>(size.height()), std::memory_order_release);
}

void ShaderNodeRhi::setTime(double time)
{
    m_pass.setTime(time);
}

void ShaderNodeRhi::setTimeDelta(float delta)
{
    m_pass.setTimeDelta(delta);
}

void ShaderNodeRhi::setFrame(int frame)
{
    m_pass.setFrame(frame);
}

void ShaderNodeRhi::setResolution(float width, float height)
{
    m_pass.setResolution(width, height);
}

void ShaderNodeRhi::setMousePosition(const QPointF& pos)
{
    m_pass.setMousePosition(pos);
}

void ShaderNodeRhi::setIsReversed(bool reverse)
{
    m_pass.setIsReversed(reverse);
}

void ShaderNodeRhi::setLegSeed(float seed)
{
    m_pass.setLegSeed(seed);
}

void ShaderNodeRhi::setCustomParams(int index, const QVector4D& params)
{
    m_pass.setCustomParams(index, params);
}

void ShaderNodeRhi::setCustomColor(int index, const QColor& color)
{
    m_pass.setCustomColor(index, color);
}

void ShaderNodeRhi::setSurfaceOpacity(float opacity)
{
    m_pass.setSurfaceOpacity(opacity);
}

void ShaderNodeRhi::setSurfaceScale(float scale)
{
    m_pass.setSurfaceScale(scale);
}

void ShaderNodeRhi::setSurfaceFocused(bool focused)
{
    m_pass.setSurfaceFocused(focused);
}

void ShaderNodeRhi::setSurfaceSize(float width, float height)
{
    m_pass.setSurfaceSize(width, height);
}

void ShaderNodeRhi::setBackdropRect(float x, float y, float w, float h)
{
    m_pass.setBackdropRect(x, y, w, h);
}

void ShaderNodeRhi::setSurfaceFrameTopLeft(float x, float y)
{
    m_pass.setSurfaceFrameTopLeft(x, y);
}

void ShaderNodeRhi::setSurfaceFrameSize(float width, float height)
{
    m_pass.setSurfaceFrameSize(width, height);
}

void ShaderNodeRhi::setAppField0(int value)
{
    m_pass.setAppField0(value);
}

void ShaderNodeRhi::setAppField1(int value)
{
    m_pass.setAppField1(value);
}

bool ShaderNodeRhi::setExtraBinding(int binding, QRhiTexture* texture, QRhiSampler* sampler)
{
    return m_pass.setExtraBinding(binding, texture, sampler);
}

bool ShaderNodeRhi::removeExtraBinding(int binding)
{
    return m_pass.removeExtraBinding(binding);
}

void ShaderNodeRhi::setGridSubdivisions(int subdivisions)
{
    m_pass.setGridSubdivisions(subdivisions);
}

void ShaderNodeRhi::setAudioSpectrum(const QVector<float>& spectrum)
{
    m_pass.setAudioSpectrum(spectrum);
}

void ShaderNodeRhi::setAudioSpectrumSpan(std::span<const float> spectrum)
{
    m_pass.setAudioSpectrumSpan(spectrum);
}

void ShaderNodeRhi::setUserTexture(int slot, const QImage& image)
{
    m_pass.setUserTexture(slot, image);
}

void ShaderNodeRhi::setUserTextureWrap(int slot, const QString& wrap)
{
    if (m_pass.setUserTextureWrap(slot, wrap)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

void ShaderNodeRhi::setWallpaperTexture(const QImage& image)
{
    m_pass.setWallpaperTexture(image);
}

void ShaderNodeRhi::setUseWallpaper(bool use)
{
    if (m_pass.setUseWallpaper(use)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

void ShaderNodeRhi::setUseDepthBuffer(bool use)
{
    if (m_pass.setUseDepthBuffer(use)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

void ShaderNodeRhi::setSourceTextureProvider(QSGTextureProvider* provider)
{
    if (m_sourceTextureProvider.data() == provider && m_pass.hasSourceTextureOverride() == (provider != nullptr)) {
        return;
    }
    QObject::disconnect(m_sourceTextureChangedConn);
    m_sourceTextureProvider = provider;
    if (provider) {
        m_sourceTextureChangedConn = QObject::connect(provider, &QSGTextureProvider::textureChanged, [this]() {
            markDirty(QSGNode::DirtyMaterial);
        });
    }
    m_pass.setSourceTextureOverride(provider != nullptr);
}

void ShaderNodeRhi::setBufferShaderPath(const QString& path)
{
    m_pass.setBufferShaderPath(path);
}

void ShaderNodeRhi::setBufferShaderPaths(const QStringList& paths)
{
    m_pass.setBufferShaderPaths(paths);
}

void ShaderNodeRhi::invalidateBufferShaders()
{
    m_pass.invalidateBufferShaders();
}

void ShaderNodeRhi::setBufferFeedback(bool enable)
{
    m_pass.setBufferFeedback(enable);
}

void ShaderNodeRhi::setBufferScale(qreal scale)
{
    m_pass.setBufferScale(scale);
}

void ShaderNodeRhi::setBufferScales(const QList<qreal>& scales)
{
    m_pass.setBufferScales(scales);
}

void ShaderNodeRhi::setBufferScales(const QVariantList& scales)
{
    m_pass.setBufferScales(scales);
}

void ShaderNodeRhi::setHalfFloatBuffers(bool enable)
{
    m_pass.setHalfFloatBuffers(enable);
}

void ShaderNodeRhi::setBufferWrap(const QString& wrap)
{
    if (m_pass.setBufferWrap(wrap)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

void ShaderNodeRhi::setBufferWraps(const QStringList& wraps)
{
    if (m_pass.setBufferWraps(wraps)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

void ShaderNodeRhi::setBufferFilter(const QString& filter)
{
    if (m_pass.setBufferFilter(filter)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

void ShaderNodeRhi::setBufferFilters(const QStringList& filters)
{
    if (m_pass.setBufferFilters(filters)) {
        markDirty(QSGNode::DirtyMaterial);
    }
}

bool ShaderNodeRhi::loadVertexShader(const QString& path)
{
    return m_pass.loadVertexShader(path);
}

bool ShaderNodeRhi::loadFragmentShader(const QString& path)
{
    return m_pass.loadFragmentShader(path);
}

void ShaderNodeRhi::setVertexShaderSource(const QString& source)
{
    m_pass.setVertexShaderSource(source);
}

void ShaderNodeRhi::setFragmentShaderSource(const QString& source)
{
    m_pass.setFragmentShaderSource(source);
}

bool ShaderNodeRhi::isShaderReady() const
{
    return m_pass.isShaderReady();
}

QString ShaderNodeRhi::shaderError() const
{
    return m_pass.shaderError();
}

void ShaderNodeRhi::invalidateShader()
{
    m_pass.invalidateShader();
}

void ShaderNodeRhi::clearBakedShader()
{
    m_pass.clearBakedShader();
}

void ShaderNodeRhi::invalidateUniforms()
{
    m_pass.invalidateUniforms();
}

void ShaderNodeRhi::setShaderIncludePaths(const QStringList& paths)
{
    m_pass.setShaderIncludePaths(paths);
}

void ShaderNodeRhi::setParamPreamble(const QString& preamble)
{
    m_pass.setParamPreamble(preamble);
}

void ShaderNodeRhi::setEntryScaffold(const QString& prologue, const QList<PhosphorShaders::EntryCandidate>& candidates)
{
    m_pass.setEntryScaffold(prologue, candidates);
}

} // namespace PhosphorRendering
