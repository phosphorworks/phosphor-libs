// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "internal.h"

#include <QQuickWindow>
#include <QtMath>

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
    qreal itemWidth = 0.0;
    qreal itemHeight = 0.0;
    {
        std::lock_guard<std::mutex> guard(m_itemMutex);
        if (!m_itemValid.load(std::memory_order_acquire) || !m_item || !m_item->window()) {
            qCDebug(lcShaderNode) << "prepare(): bail, itemValid:" << m_itemValid.load()
                                  << "item:" << (m_item != nullptr) << "window:" << (m_item && m_item->window());
            return;
        }
        QQuickWindow* win = m_item->window();
        rhi = win->rhi();
        itemWidth = m_item->width();
        itemHeight = m_item->height();
    }
    m_cachedWidth.store(static_cast<float>(itemWidth), std::memory_order_release);
    m_cachedHeight.store(static_cast<float>(itemHeight), std::memory_order_release);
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

    m_pass.prepare(rhi, cb, rt, QRectF(0, 0, itemWidth, itemHeight), static_cast<float>(inheritedOpacity()));
}

void ShaderNodeRhi::render(const RenderState* state)
{
    Q_UNUSED(state)
    if (!m_pass.isReadyToRender()) {
        return;
    }
    QRhiCommandBuffer* cb = commandBuffer();
    QRhiRenderTarget* rt = renderTarget();
    if (!cb || !rt) {
        return;
    }

    const QSize outputSize = rt->pixelSize();
    bool offScreen = false;
    bool isLayerFbo = false;
    QRect layerRect;
    QRectF directRectPx;
    {
        std::lock_guard<std::mutex> guard(m_itemMutex);
        if (!m_itemValid.load(std::memory_order_acquire) || !m_item || !m_item->window() || m_item->width() <= 0
            || m_item->height() <= 0) {
            offScreen = true;
        } else {
            QQuickWindow* win = m_item->window();
            const qreal dpr = win->devicePixelRatio();
            const int itemPxW = qRound(m_item->width() * dpr);
            const int itemPxH = qRound(m_item->height() * dpr);
            const int isLayerTolerance = qCeil(dpr) + 1;
            isLayerFbo = qAbs(outputSize.width() - itemPxW) <= isLayerTolerance
                && qAbs(outputSize.height() - itemPxH) <= isLayerTolerance;
            if (isLayerFbo) {
                layerRect = QRect(0, 0, itemPxW, itemPxH);
            } else {
                const QRectF mapped =
                    m_item->mapRectToItem(win->contentItem(), QRectF(0, 0, m_item->width(), m_item->height()));
                directRectPx = QRectF(QPointF(mapped.left() * dpr, mapped.top() * dpr),
                                      QPointF(mapped.right() * dpr, mapped.bottom() * dpr));
            }
        }
    }
    if (offScreen) {
        return;
    }

    if (isLayerFbo) {
        m_pass.render(cb, rt, DrawViewport{layerRect, layerRect});
    } else {
        m_pass.render(cb, rt, directRectPx);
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
