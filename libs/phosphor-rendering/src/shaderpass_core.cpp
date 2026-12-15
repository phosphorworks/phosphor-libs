// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "core_internal.h"

#include <PhosphorRendering/ShaderCompiler.h>
#include <PhosphorShaders/BaseUniformProfile.h>
#include <PhosphorShaders/ShaderParamPreamble.h>

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QTextStream>
#include <QtMath>

namespace PhosphorRendering {

Q_LOGGING_CATEGORY(lcShaderPass, "phosphorrendering.shadernode")

namespace {

struct ShaderCacheEntry
{
    QShader vertex;
    QShader fragment;
};
// Filename-based cache (vertex+fragment pair, keyed by path+mtime).
// Separate from ShaderCompiler's source-based cache — this one avoids
// re-reading and re-expanding files when the mtime hasn't changed.
using ShaderCache = QHash<QByteArray, ShaderCacheEntry>;

// Access both the cache and its mutex through accessors so ShaderCompiler::
// clearCache() (defined in shadercompiler.cpp) can fan out to both caches
// in one place. Without this fan-out, a hot-reload that called clearCache()
// would wipe the source-hash cache while the filename cache kept serving
// stale baked shaders.
ShaderCache& filenameShaderCache()
{
    static ShaderCache c;
    return c;
}
QMutex& filenameShaderCacheMutex()
{
    static QMutex m;
    return m;
}

// Bound on the final vertex+fragment QShader pairs for actively-rendering
// shaders. A miss re-bakes via ShaderCompiler, which now hits the persistent
// on-disk cache (a fast deserialize, not a glslang compile), so a tight bound
// trades a little disk I/O on shader switches for markedly lower resident memory
// (each entry is two multi-variant QShaders). Eviction here is arbitrary-order
// (shaderCacheEvictOne erases an unspecified QHash entry, not the LRU), so the
// bound must comfortably exceed the live working set — one pair per screen per
// active shader/animation pass — to avoid evicting a hot entry. 24 covers
// realistic multi-monitor setups with margin; a disk-backed re-bake is the
// worst case if it ever overflows.
constexpr int kShaderCacheMaxSize = 24;

static void shaderCacheEvictOne()
{
    auto& cache = filenameShaderCache();
    if (cache.isEmpty())
        return;
    cache.erase(cache.begin());
}

static constexpr char kShaderCacheKeyDelim = '\0';

} // anonymous namespace

/// Build a fingerprint over a list of canonical include paths. Each
/// included file contributes its canonical path + mtime, separated by
/// the standard delimiter. Stable across runs (mtime is fs metadata)
/// but invalidates the cache the moment ANY transitively-included
/// header is modified — closing the gap that previously let an edit
/// to `data/overlays/shared/common.glsl` (e.g. a UBO layout change) be
/// silently masked by a per-`.frag`/`.vert` cache hit because the
/// top-level shader file's mtime didn't change. Call at expansion time
/// (see the declaration in core_internal.h for the TOCTOU rationale).
///
/// Sort the input first so the order in which the resolver walked
/// nested `#include` directives doesn't affect the fingerprint —
/// otherwise a re-ordering of `#include` lines inside the same shader
/// would produce a fresh key even when the included content is
/// identical, costing a needless re-bake. The set of files matters,
/// the visit order doesn't.
QByteArray includeFingerprint(QStringList paths)
{
    QByteArray fp;
    paths.sort();
    paths.removeDuplicates();
    for (const QString& p : paths) {
        const qint64 mtime = QFileInfo(p).lastModified().toMSecsSinceEpoch();
        fp.append(p.toUtf8());
        fp.append(kShaderCacheKeyDelim);
        fp.append(QByteArray::number(mtime));
        fp.append(kShaderCacheKeyDelim);
    }
    return fp;
}

namespace {

QByteArray shaderCacheKey(const QString& vertPath, qint64 vertMtime, const QByteArray& vertIncludeFp,
                          const QString& fragPath, qint64 fragMtime, const QByteArray& fragIncludeFp,
                          const QString& paramPreamble, const QByteArray& entryFp)
{
    QByteArray key = vertPath.toUtf8();
    key.append(kShaderCacheKeyDelim);
    key.append(QByteArray::number(vertMtime));
    key.append(kShaderCacheKeyDelim);
    key.append(vertIncludeFp);
    key.append(kShaderCacheKeyDelim);
    key.append(fragPath.toUtf8());
    key.append(kShaderCacheKeyDelim);
    key.append(QByteArray::number(fragMtime));
    key.append(kShaderCacheKeyDelim);
    key.append(fragIncludeFp);
    key.append(kShaderCacheKeyDelim);
    // T1.1: the generated named-param preamble is spliced into the fragment
    // source before baking, so it is part of the compiled SPIR-V and MUST be
    // part of the key. Without this, a metadata param edit (which rewrites the
    // preamble but leaves the .frag mtime untouched) would serve stale SPIR-V,
    // and the live load + warm-bake could disagree on the spliced source while
    // colliding on the same key. The preamble is small (a handful of #defines)
    // so appending it verbatim — mirroring how includeFingerprint appends raw
    // paths — keeps the key honest without a hashing round-trip.
    key.append(paramPreamble.toUtf8());
    key.append(kShaderCacheKeyDelim);
    // T1.4: the entry-point scaffold (prologue + generated main()) is assembled
    // into the fragment source before baking, so — like the preamble — it is
    // part of the SPIR-V and must be part of the key. Empty for the
    // animation / traditional path, so the key is unchanged there.
    key.append(entryFp);
    return key;
}

} // anonymous namespace

// Fan-out hook called from ShaderCompiler::clearCache(). Defined in this TU
// because the filename cache is private here; declared in core_internal.h so the
// compiler TU can see it without cross-cpp forward references.
void clearFilenameShaderCache()
{
    QMutexLocker lock(&filenameShaderCacheMutex());
    filenameShaderCache().clear();
}

QString ShaderPass::loadAndExpandShader(const QString& path, QString* outError)
{
    return ShaderCompiler::loadAndExpand(path, m_shaderIncludePaths, outError);
}

QString ShaderPass::loadAndExpandShaderTracked(const QString& path, QStringList* outIncludedPaths, QString* outError)
{
    return ShaderCompiler::loadAndExpand(path, m_shaderIncludePaths, outError, outIncludedPaths);
}

void ShaderPass::setRequestFrameCallback(std::function<void()> callback)
{
    m_requestFrameCallback = std::move(callback);
}

void ShaderPass::requestAnotherFrame() const
{
    if (m_requestFrameCallback) {
        m_requestFrameCallback();
    }
}

ShaderPass::ShaderPass(std::unique_ptr<PhosphorShaders::IUboProfile> profile)
    : m_uboProfile(profile ? std::move(profile) : std::make_unique<PhosphorShaders::BaseUniformProfile>())
{
    // 1x1 transparent fallback for when textures are disabled
    m_transparentFallbackImage = QImage(1, 1, QImage::Format_RGBA8888);
    m_transparentFallbackImage.fill(Qt::transparent);
}

ShaderPass::~ShaderPass()
{
    releaseRhiResources();
}

bool ShaderPass::isReadyToRender() const
{
    return m_shaderReady && m_pipeline && m_srb;
}

// ============================================================================
// prepare() — resource initialization + shader baking + texture/uniform upload
// ============================================================================

bool ShaderPass::renderingIntoTexture(QRhiRenderTarget* rt)
{
    return rt && rt->resourceType() == QRhiResource::TextureRenderTarget;
}

void ShaderPass::prepare(QRhi* rhi, QRhiCommandBuffer* cb, QRhiRenderTarget* rt, const QRectF& rect, float opacity)
{
    if (!rhi || !cb || !rt) {
        qCDebug(lcShaderPass) << "prepare(): bail — rhi:" << (rhi != nullptr) << "cb:" << (cb != nullptr)
                              << "rt:" << (rt != nullptr);
        return;
    }

    if (!m_resolutionExplicit && rect.width() > 0.0 && rect.height() > 0.0) {
        const float w = static_cast<float>(rect.width());
        const float h = static_cast<float>(rect.height());
        if (m_width != w || m_height != h) {
            m_width = w;
            m_height = h;
            m_uniformsDirty = true;
            m_sceneDataDirty = true;
        }
    }

    if (m_inheritedOpacity != opacity) {
        m_inheritedOpacity = opacity;
        if (m_uboProfile->readsQtOpacity()) {
            m_uniformsDirty = true;
            m_sceneDataDirty = true;
        }
    }

    // Window-vs-texture retarget detection. The qt_Matrix NDC Y-flip is
    // per-render-target (see syncBaseUniforms): retargeting this pass between a
    // swapchain/window and an offscreen texture target requires a full UBO
    // re-upload so offset 0 (qt_Matrix) updates.
    const bool intoTextureTarget = renderingIntoTexture(rt);
    if (m_lastTargetWasTexture.has_value() && *m_lastTargetWasTexture != intoTextureTarget) {
        m_uniformsDirty = true;
        m_didFullUploadOnce = false;
    }
    m_lastTargetWasTexture = intoTextureTarget;

    const int uboSize = m_uboProfile->baseSize() + (m_uniformExtension ? m_uniformExtension->extensionSize() : 0);

    if (!m_initialized) {
        // Do NOT set m_initialized = true until every resource below has been
        // created successfully.
        qCInfo(lcShaderPass) << "ShaderPass INIT — backend:" << rhi->backendName()
                             << "driver:" << rhi->driverInfo().deviceName
                             << "Y-up framebuffer:" << rhi->isYUpInFramebuffer() << "RT pixelSize:" << rt->pixelSize()
                             << "rect size:" << rect.width() << "x" << rect.height() << "iResolution:" << m_width << "x"
                             << m_height << "UBO size:" << uboSize;
        // Create VBO (fullscreen quad)
        m_vbo.reset(
            rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(RhiConstants::QuadVertices)));
        // Every failure arm in this block tears down through releaseRhiResources()
        // rather than its own list of resets. The lists were hand-rolled, one per
        // failure arm, and had to be kept in step as resources were added. The
        // helper is a superset of all of them. It does NOT clear
        // m_shaderError, so the message each arm sets just above survives to the
        // item's status block.
        //
        // It costs more than the lists did, and the cost is real rather than
        // theoretical: the helper also drops the baked shaders and re-arms every
        // bake flag, so a transient init failure throws away a valid bake. The
        // main pair re-bakes from retained sources, but a MULTI-buffer pack
        // re-READS every buffer pass from disk on the render thread, because
        // bakeBufferShaders has no per-pass source cache. Bounded, and only on an
        // already-degraded path. Do NOT justify this by "a stale baked shader":
        // there is no reachable state where an init failure was exposed to one.
        if (!m_vbo->create()) {
            m_shaderError = QStringLiteral("Failed to create vertex buffer");
            releaseRhiResources();
            return;
        }
        m_ubo.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, uboSize));
        if (!m_ubo->create()) {
            m_shaderError = QStringLiteral("Failed to create uniform buffer");
            releaseRhiResources();
            return;
        }
        // Audio spectrum texture (binding 10): 1x1 dummy when disabled
        m_audioSpectrumTexture.reset(rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1)));
        if (!m_audioSpectrumTexture->create()) {
            m_shaderError = QStringLiteral("Failed to create audio spectrum texture");
            releaseRhiResources();
            return;
        }
        m_audioSpectrumSampler.reset(rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                                     QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        if (!m_audioSpectrumSampler->create()) {
            m_shaderError = QStringLiteral("Failed to create audio spectrum sampler");
            releaseRhiResources();
            return;
        }
        // User texture slots (bindings 11-14): 1x1 dummy textures
        bool userTexturesOk = true;
        for (int i = 0; i < kMaxUserTextures; ++i) {
            m_userTextures[i].reset(rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1)));
            if (!m_userTextures[i]->create()) {
                m_shaderError = QStringLiteral("Failed to create user texture ") + QString::number(i);
                userTexturesOk = false;
                break;
            }
            const QRhiSampler::AddressMode addr = wrapModeToRhiAddress(m_userTextureWraps[i]);
            m_userTextureSamplers[i].reset(
                rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, addr, addr));
            if (!m_userTextureSamplers[i]->create()) {
                m_shaderError = QStringLiteral("Failed to create user texture sampler ") + QString::number(i);
                userTexturesOk = false;
                break;
            }
            m_userTextureDirty[i] = true;
        }
        if (!userTexturesOk) {
            releaseRhiResources();
            return;
        }
        // Desktop wallpaper texture (binding 15): 1x1 dummy
        m_wallpaperTexture.reset(rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1)));
        if (!m_wallpaperTexture->create()) {
            m_shaderError = QStringLiteral("Failed to create wallpaper texture");
            releaseRhiResources();
            return;
        }
        m_wallpaperSampler.reset(rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                                 QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        if (!m_wallpaperSampler->create()) {
            m_shaderError = QStringLiteral("Failed to create wallpaper sampler");
            releaseRhiResources();
            return;
        }
        m_wallpaperDirty = true;
        // Every create() succeeded — commit the init flag last.
        m_initialized = true;
    }

    if (m_shaderDirty && !m_usingBakedShaders) {
        m_shaderDirty = false;
        m_shaderReady = false;
        m_shaderError.clear();
        if (m_vertexShaderSource.isEmpty() || m_fragmentShaderSource.isEmpty()) {
            m_shaderError = QStringLiteral("Vertex or fragment shader source is empty");
            // Match the warning level used by the compile-failure paths below
            // (lines further down). Without this, a fragment-only consumer
            // that lands here loops at "render(): bail — shaderReady: false"
            // forever with no diagnostic indicating which stage is missing.
            qCWarning(lcShaderPass) << "Shader bake aborted:" << m_shaderError
                                    << "vertSrcEmpty=" << m_vertexShaderSource.isEmpty()
                                    << "fragSrcEmpty=" << m_fragmentShaderSource.isEmpty();
            return;
        }

        // Include fingerprints were computed at load time (see the member
        // doc) — re-statting here would race a concurrent include edit.
        const QByteArray entryFp = entryScaffoldFingerprint(m_entryPrologue, m_entryCandidates);
        const QByteArray cacheKey = shaderCacheKey(m_vertexPath, m_vertexMtime, m_vertexIncludeFp, m_fragmentPath,
                                                   m_fragmentMtime, m_fragmentIncludeFp, m_paramPreamble, entryFp);
        if (!m_vertexPath.isEmpty() && !m_fragmentPath.isEmpty()) {
            QMutexLocker lock(&filenameShaderCacheMutex());
            auto& cache = filenameShaderCache();
            auto it = cache.constFind(cacheKey);
            if (it != cache.constEnd()) {
                m_vertexShader = it->vertex;
                m_fragmentShader = it->fragment;
                m_shaderReady = true;
                m_pipeline.reset();
                m_srb.reset();
                // Reset the feedback-pair SRB too: leaving it pointing at the
                // previous pipeline format risks a stale binding when feedback
                // toggles concurrently with a shader swap.
                m_srbB.reset();
            }
        }

        if (!m_shaderReady) {
            // Splice the p_<id> preamble into the VERTEX stage too. The kwin
            // path splices one preamble for both stages, and geometry packs
            // (phosphor-stream) read p_ params in their verts, so leaving
            // the vertex un-spliced made the same source compile on one
            // runtime and fail on the other. Spliced at compile rather than
            // load so a preamble set after the vertex source still applies;
            // the cache key already carries m_paramPreamble. Empty = no-op.
            const QString splicedVert = PhosphorShaders::spliceAfterVersion(m_vertexShaderSource, m_paramPreamble);
            auto vertResult = ShaderCompiler::compile(splicedVert.toUtf8(), QShader::VertexStage);
            m_vertexShader = vertResult.shader;
            if (!m_vertexShader.isValid()) {
                m_shaderError = QStringLiteral("Vertex shader: ")
                    + (vertResult.error.isEmpty() ? QStringLiteral("compilation failed (no details)")
                                                  : vertResult.error);
                // Surface compile errors at warning level — without this,
                // the only sign of a broken shader is the per-frame
                // "render(): bail — shaderReady: false" debug message,
                // which buries the actual GLSL diagnostic.
                qCWarning(lcShaderPass) << "Shader compile failed for" << m_vertexPath << ":" << m_shaderError;
                return;
            }
            auto fragResult = ShaderCompiler::compile(m_fragmentShaderSource.toUtf8(), QShader::FragmentStage);
            m_fragmentShader = fragResult.shader;
            if (!m_fragmentShader.isValid()) {
                m_shaderError = QStringLiteral("Fragment shader: ")
                    + (fragResult.error.isEmpty() ? QStringLiteral("compilation failed (no details)")
                                                  : fragResult.error);
                qCWarning(lcShaderPass) << "Shader compile failed for" << m_fragmentPath << ":" << m_shaderError;
                return;
            }
            m_shaderReady = true;
            m_pipeline.reset();
            m_srb.reset();
            m_srbB.reset();
            if (!m_vertexPath.isEmpty() && !m_fragmentPath.isEmpty()) {
                QMutexLocker lock(&filenameShaderCacheMutex());
                auto& cache = filenameShaderCache();
                if (cache.size() >= kShaderCacheMaxSize) {
                    shaderCacheEvictOne();
                }
                cache[cacheKey] = ShaderCacheEntry{m_vertexShader, m_fragmentShader};
            }
        }
    }

    // Multi-pass: bake buffer fragment shader(s) when path(s) set
    bakeBufferShaders();

    if (!m_shaderReady) {
        return;
    }

    // Image-pass grid mesh (setGridSubdivisions). Built lazily here — after
    // the shader-ready gate, so a node whose shader never compiles does not
    // hold grid buffers it can never draw, which grow with the square of the density — rather than in the init
    // block, because the density can change over the node's life (a metadata
    // hot-reload, a pack switch on a reused item); the setter drops the
    // buffers and the pipeline, and this block rebuilds both lazily.
    // Immutable buffers, uploaded once below alongside the quad VBO.
    if (m_gridSubdivisions > 0 && !m_gridVbo && !m_gridBuffersFailed) {
        const int n = m_gridSubdivisions;
        const int verts = (n + 1) * (n + 1);
        m_gridIndexCount = n * n * 6;
        m_gridVbo.reset(
            rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(verts) * 4 * sizeof(float)));
        m_gridIbo.reset(rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer,
                                       quint32(m_gridIndexCount) * sizeof(quint16)));
        if (!m_gridVbo->create() || !m_gridIbo->create()) {
            // Degrade to the quad rather than failing the node: the pack
            // still renders, only without per-vertex deformation density.
            // LATCH the failure instead of zeroing m_gridSubdivisions — the
            // owning item re-pushes its own count on every sync, so a zero
            // here would be undone by setGridSubdivisions next frame and
            // this create() (and its warning) would retry at frame rate.
            // The latch clears on a density change or device loss.
            qCWarning(lcShaderPass) << "Failed to create grid mesh buffers — falling back to the quad";
            m_gridVbo.reset();
            m_gridIbo.reset();
            m_gridIndexCount = 0;
            m_gridBuffersFailed = true;
            m_pipeline.reset();
        } else {
            m_gridUploaded = false;
        }
    }
    const bool gridNeedsUpload = gridActive() && m_gridVbo && !m_gridUploaded;
    // Batch first: the mesh is ~1.83 MB at max density and a pool-exhausted frame built then dropped it.
    QRhiResourceUpdateBatch* gridBatch = gridNeedsUpload ? rhi->nextResourceUpdateBatch() : nullptr;
    if (gridNeedsUpload && !gridBatch) {
        // Batch pool exhausted mid-record (the 64-batch limit has been
        // hit in this codebase before). render() skips the frame while
        // the grid is pending, and a STATIC item gets no further
        // prepare() on its own — request one so the upload retries next
        // frame instead of leaving the item blank indefinitely.
        requestAnotherFrame();
    }
    if (gridBatch) {
        const int n = m_gridSubdivisions;
        // Same layout and corner values as RhiConstants::QuadVertices:
        // clip-space position, then a texCoord that runs 0..1 with v = 0 at
        // clip y = -1, so a 1-cell grid is bit-identical to the quad.
        QVector<float> vertexData;
        vertexData.reserve((n + 1) * (n + 1) * 4);
        for (int row = 0; row <= n; ++row) {
            const float t = float(row) / float(n);
            for (int col = 0; col <= n; ++col) {
                const float s = float(col) / float(n);
                vertexData.append(-1.0f + 2.0f * s);
                vertexData.append(-1.0f + 2.0f * t);
                vertexData.append(s);
                vertexData.append(t);
            }
        }
        QVector<quint16> indexData;
        indexData.reserve(m_gridIndexCount);
        for (int row = 0; row < n; ++row) {
            for (int col = 0; col < n; ++col) {
                const quint16 tl = quint16(row * (n + 1) + col);
                const quint16 tr = quint16(tl + 1);
                const quint16 bl = quint16(tl + n + 1);
                const quint16 br = quint16(bl + 1);
                indexData.append(tl);
                indexData.append(tr);
                indexData.append(bl);
                indexData.append(tr);
                indexData.append(br);
                indexData.append(bl);
            }
        }
        gridBatch->uploadStaticBuffer(m_gridVbo.get(), vertexData.constData());
        gridBatch->uploadStaticBuffer(m_gridIbo.get(), indexData.constData());
        cb->resourceUpdate(gridBatch);
        m_gridUploaded = true;
    }

    // Upload textures FIRST — before any SRB or pipeline creation.
    uploadDirtyTextures(rhi, cb, rt);

    // Create buffer targets before the image pass SRB
    const int passCount = bufferPassCount();
    const bool multiBufferMode = isMultiBufferMode();
    const bool bufferReady = multiBufferMode ? m_multiBufferShadersReady : m_bufferShaderReady;
    // m_bufferPaths, not m_bufferPath: a leading empty entry leaves the latter
    // empty while the list is multi-entry. See bakeBufferShaders for the whole
    // failure this gate was half of.
    // ensureBufferTarget is called ONCE, at the tail of the block below. A guarded call under this
    // IDENTICAL gate used to sit here; only the DEFENSIVE arms below can differ, and no reachable
    // state for either was found, so the unconditional tail call is what carries this.
    // Late pipeline recovery
    if (passCount > 0 && bufferReady) {
        if (!multiBufferMode && m_bufferRenderTarget && !m_bufferRenderPassDescriptor
            && !m_bufferRenderTarget->renderPassDescriptor()) {
            m_bufferPipeline.reset();
            m_bufferSrb.reset();
            m_bufferSrbB.reset();
            m_bufferRenderTarget.reset();
            m_bufferRenderTargetB.reset();
            m_bufferRenderPassDescriptor.reset();
            m_bufferRenderPassDescriptorB.reset();
            m_bufferTexture.reset();
            m_bufferTextureB.reset();
            m_srb.reset();
            m_srbB.reset();
        } else if (!multiBufferMode && m_bufferFeedback && m_bufferRenderTargetB && !m_bufferRenderPassDescriptorB
                   && !m_bufferRenderTargetB->renderPassDescriptor()) {
            m_bufferPipeline.reset();
            m_bufferSrb.reset();
            m_bufferSrbB.reset();
            m_bufferRenderTargetB.reset();
            m_bufferRenderPassDescriptorB.reset();
            m_bufferTextureB.reset();
            m_srbB.reset();
        }
        if (!ensureBufferTarget(rhi) || !ensureBufferPipeline(rhi)) {
            return;
        }
    }
    if (!ensurePipeline(rhi, rt)) {
        return;
    }

    // ensurePipeline is where the 1x1 dummy channel texture is created, and the
    // uploadDirtyTextures call above already ran. Without this second attempt
    // the SRBs ensurePipeline just built bind a texture whose transparent-black
    // texel does not reach the GPU until the next frame. Still ahead of every
    // beginPass below, so the ordering is valid.
    uploadDummyChannelTexture(rhi, cb);

    // ========================================================================
    // Multipass buffer passes recorded in prepare()
    // ========================================================================
    const bool multipassSingle = !multiBufferMode && passCount > 0 && m_bufferShaderReady && m_bufferPipeline
        && m_bufferSrb && m_bufferRenderTarget && m_bufferTexture;
    const bool multipassMulti =
        multiBufferMode && m_multiBufferShadersReady && m_multiBufferTextures[0] && m_multiBufferPipelines[0];
    const bool multipassActive = multipassSingle || multipassMulti;

    if (multipassActive) {
        const QColor clearColor(0, 0, 0, 0);
        // Pin qt_Matrix to identity for the buffer passes. The image pass
        // carries an NDC Y-flip in qt_Matrix on Y-up-in-NDC backends (see
        // shaderpass_uniforms.cpp), but the buffer/multipass FBOs are our
        // own offscreen targets whose texels the image pass later samples via
        // channelUv()/iFlipBufferY — that round-trip is already
        // backend-consistent. Flipping the buffer-write geometry would invert
        // the stored orientation and double-flip the sampled result. Restore
        // the flip-carrying value right after the loop, before render() draws.
        if (m_ubo) {
            static constexpr float kIdentity4x4[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                                       0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            QRhiResourceUpdateBatch* identityBatch = rhi->nextResourceUpdateBatch();
            if (identityBatch) {
                identityBatch->updateDynamicBuffer(m_ubo.get(), 0, sizeof(kIdentity4x4), kIdentity4x4);
                cb->resourceUpdate(identityBatch);
            } else {
                // Pool exhausted: the passes below would run against the FLIP-CARRYING matrix and
                // write their geometry inverted, and the image pass would double-flip the sampled
                // result. No flag can re-drive this — the pin is unconditional per-frame code — so
                // only another prepare() re-pins, and the argument that makes the RESTORE below
                // merely latent does NOT apply: a profile pushing the matrix region on a dirty flag
                // pushes the very value this pin overwrites.
                requestAnotherFrame();
            }
        }
        if (multiBufferMode) {
            const int n = passCount;
            for (int i = 0; i < n; ++i) {
                if (!m_multiBufferTextures[i] || !m_multiBufferRenderTargets[i] || !m_multiBufferPipelines[i]
                    || !m_multiBufferSrbs[i]) {
                    continue;
                }
                QSize ps = m_multiBufferTextures[i]->pixelSize();
                cb->beginPass(m_multiBufferRenderTargets[i].get(), clearColor, {1.0f, 0});
                cb->setGraphicsPipeline(m_multiBufferPipelines[i].get());
                cb->setViewport(QRhiViewport(0, 0, ps.width(), ps.height()));
                cb->setScissor(QRhiScissor(0, 0, ps.width(), ps.height()));
                cb->setShaderResources(m_multiBufferSrbs[i].get());
                QRhiCommandBuffer::VertexInput vbufBinding(m_vbo.get(), 0);
                cb->setVertexInput(0, 1, &vbufBinding);
                cb->draw(4);
                cb->endPass();

                // A pass declared "mipmap" samples through a mip chain, and the
                // chain only exists if something fills it. The sampler's mip
                // filter alone selected between levels that were never written.
                // Guarded on the texture actually having been allocated with the
                // flags, since ensureBufferTarget falls back to a single level
                // when a backend refuses a mipmapped target for this format.
                if (m_bufferFilters[static_cast<size_t>(i)] == QLatin1String("mipmap")
                    && m_multiBufferTextures[i]->flags().testFlag(QRhiTexture::UsedWithGenerateMips)) {
                    if (QRhiResourceUpdateBatch* mips = rhi->nextResourceUpdateBatch()) {
                        mips->generateMips(m_multiBufferTextures[i].get());
                        cb->resourceUpdate(mips);
                    }
                }

                if (i + 1 < n && m_ubo) {
                    // Inter-pass write→read barrier only: re-uploading 4 bytes at
                    // offset 0 (the first float of qt_Matrix) forces the backend to
                    // serialize pass i's writes before pass i+1 samples its output.
                    // qt_Matrix[0] is 1.0 in every profile (the flip lives at index 5),
                    // so this writes what the pin already put there: a sync hint, not a
                    // data update. Nothing re-pins between passes; the restore after the
                    // loop is the only other write to offset 0.
                    if (QRhiResourceUpdateBatch* barrier = rhi->nextResourceUpdateBatch()) {
                        barrier->updateDynamicBuffer(m_ubo.get(), 0, 4, m_uboProfile->mutableData());
                        cb->resourceUpdate(barrier);
                    }
                }
            }
        } else {
            if (m_bufferFeedback && !m_bufferFeedbackCleared && m_bufferRenderTarget && m_bufferRenderTargetB) {
                cb->beginPass(m_bufferRenderTarget.get(), clearColor, {1.0f, 0});
                cb->endPass();
                cb->beginPass(m_bufferRenderTargetB.get(), clearColor, {1.0f, 0});
                cb->endPass();
                m_bufferFeedbackCleared = true;
                // iFrame is computed as `cleared ? m_frame : 0` in syncBaseUniforms()
                // and lives in K_TIME_BLOCK (offsets 68-79). The transition we just
                // made invalidates whatever iFrame was uploaded at the top of this
                // prepare() pass, so force a time-block re-upload on the next frame
                // AND ask for that frame, since a flag raised in prepare() schedules
                // nothing by itself (the rule the re-arm site below and the uniforms
                // grow arm both follow). Without both, iFrame stays 0 for one frame.
                m_timeDirty = true;
                m_uniformsDirty = true;
                requestAnotherFrame();
            }
            const int writeIndex = m_bufferFeedback ? (m_frame % 2) : 0;
            QRhiTextureRenderTarget* bufferRT = (m_bufferFeedback && writeIndex == 1 && m_bufferRenderTargetB)
                ? m_bufferRenderTargetB.get()
                : m_bufferRenderTarget.get();
            QRhiShaderResourceBindings* bufferSrb =
                (m_bufferFeedback && writeIndex == 1 && m_bufferSrbB) ? m_bufferSrbB.get() : m_bufferSrb.get();
            QRhiTexture* writtenTexture = (m_bufferFeedback && writeIndex == 1 && m_bufferTextureB)
                ? m_bufferTextureB.get()
                : m_bufferTexture.get();
            cb->beginPass(bufferRT, clearColor, {1.0f, 0});
            cb->setGraphicsPipeline(m_bufferPipeline.get());
            cb->setViewport(
                QRhiViewport(0, 0, writtenTexture->pixelSize().width(), writtenTexture->pixelSize().height()));
            cb->setScissor(
                QRhiScissor(0, 0, writtenTexture->pixelSize().width(), writtenTexture->pixelSize().height()));
            cb->setShaderResources(bufferSrb);
            QRhiCommandBuffer::VertexInput vbufBinding(m_vbo.get(), 0);
            cb->setVertexInput(0, 1, &vbufBinding);
            cb->draw(4);
            cb->endPass();

            // The single-pass twin of the mip generation in the multi-buffer
            // loop above. The texture written this frame is the ping-pong slot,
            // not always slot A, so mip the one that was actually drawn into.
            if (m_bufferFilters[0] == QLatin1String("mipmap") && writtenTexture
                && writtenTexture->flags().testFlag(QRhiTexture::UsedWithGenerateMips)) {
                if (QRhiResourceUpdateBatch* mips = rhi->nextResourceUpdateBatch()) {
                    mips->generateMips(writtenTexture);
                    cb->resourceUpdate(mips);
                }
            }
        }

        // Resource flush after buffer passes (Vulkan barrier hint). Doubles as
        // the restore of the image-pass qt_Matrix (carrying the NDC Y-flip)
        // that the buffer passes above pinned to identity — render() draws the
        // image pass against this value. Uploads the full 64-byte qt_Matrix
        // (offset 0) rather than the prior 4-byte touch.
        if (m_ubo) {
            QRhiResourceUpdateBatch* barrier = rhi->nextResourceUpdateBatch();
            if (barrier) {
                // qt_Matrix is the leading mat4 of every UBO profile (offset 0),
                // so mutableData() points directly at it.
                barrier->updateDynamicBuffer(m_ubo.get(), 0, 16 * sizeof(float), m_uboProfile->mutableData());
                cb->resourceUpdate(barrier);
            } else {
                // Pool exhausted, and this one cannot just wait for the flag it left set, because
                // there is no flag: K_MATRIX_OPACITY is REFERENCE ONLY, so dirtyRegions() never
                // emits it and the matrix bytes reach the GPU through fullUploadRegions() alone.
                // Without this the identity the buffer passes pinned would stay on the GPU
                // INDEFINITELY rather than for one frame, drawing the image pass upside down on a
                // Y-up-in-NDC backend. Re-arming the full upload is what covers offset 0 again.
                // Latent today rather than live: no bundled animation pack is multipass, overlay
                // packs render into a texture so the pinned identity is what they want anyway, and
                // SurfaceUniformProfile pushes the matrix region on any dirty flag. The first
                // multipass animation pack is what would have found it.
                m_didFullUploadOnce = false;
                m_uniformsDirty = true;
                requestAnotherFrame();
            }
        }
    }
}

// ============================================================================
// render() — image pass draw
// ============================================================================

void ShaderPass::render(QRhiCommandBuffer* cb, QRhiRenderTarget* rt, const QRectF& rect)
{
    if (!cb || !rt || rect.width() <= 0.0 || rect.height() <= 0.0) {
        return;
    }
    const QSize outputSize = rt->pixelSize();
    const int sceneLeftPx = qRound(rect.left());
    const int sceneRightPx = qRound(rect.right());
    const int sceneTopPx = qRound(rect.top());
    const int sceneBottomPx = qRound(rect.bottom());
    const int drawPxW = sceneRightPx - sceneLeftPx;
    const int drawPxH = sceneBottomPx - sceneTopPx;
    if (drawPxW <= 0 || drawPxH <= 0) {
        return;
    }
    const int rawVpX = sceneLeftPx;
    const int rawVpY = outputSize.height() - sceneBottomPx;
    const int leftPx = qMax(0, rawVpX);
    const int bottomPx = qMax(0, rawVpY);
    const int rightPx = qMin(outputSize.width(), rawVpX + drawPxW);
    const int topPx = qMin(outputSize.height(), rawVpY + drawPxH);
    if (leftPx >= rightPx || bottomPx >= topPx) {
        return;
    }
    render(cb, rt,
           DrawViewport{QRect(rawVpX, rawVpY, drawPxW, drawPxH),
                        QRect(leftPx, bottomPx, rightPx - leftPx, topPx - bottomPx)});
}

void ShaderPass::render(QRhiCommandBuffer* cb, QRhiRenderTarget* rt, const DrawViewport& vp)
{
    if (!m_shaderReady || !m_pipeline || !m_srb) {
        qCDebug(lcShaderPass) << "render(): bail — shaderReady:" << m_shaderReady
                              << "pipeline:" << (m_pipeline != nullptr) << "srb:" << (m_srb != nullptr);
        return;
    }
    if (!cb || !rt || vp.viewport.width() <= 0 || vp.viewport.height() <= 0 || vp.scissor.width() <= 0
        || vp.scissor.height() <= 0) {
        return;
    }
    // Bind the pipeline first: setScissor is only valid with a bound pipeline
    // that has UsesScissor.
    cb->setGraphicsPipeline(m_pipeline.get());
    cb->setViewport(QRhiViewport(vp.viewport.x(), vp.viewport.y(), vp.viewport.width(), vp.viewport.height()));
    cb->setScissor(QRhiScissor(vp.scissor.x(), vp.scissor.y(), vp.scissor.width(), vp.scissor.height()));

    const int passCount = bufferPassCount();
    const bool multiBufferMode = isMultiBufferMode();
    const bool multipassSingle = !multiBufferMode && passCount > 0 && m_bufferShaderReady && m_bufferPipeline
        && m_bufferRenderTarget && m_bufferTexture;
    const int imageWriteIndex = multipassSingle && m_bufferFeedback ? (m_frame % 2) : 0;
    QRhiShaderResourceBindings* imageSrb =
        (multipassSingle && m_bufferFeedback && imageWriteIndex == 1 && m_srbB) ? m_srbB.get() : m_srb.get();
    cb->setShaderResources(imageSrb);
    if (gridActive()) {
        if (!m_gridVbo || !m_gridIbo || !m_gridUploaded) {
            return;
        }
        QRhiCommandBuffer::VertexInput gridBinding(m_gridVbo.get(), 0);
        cb->setVertexInput(0, 1, &gridBinding, m_gridIbo.get(), 0, QRhiCommandBuffer::IndexUInt16);
        cb->drawIndexed(m_gridIndexCount);
    } else {
        QRhiCommandBuffer::VertexInput vbufBinding(m_vbo.get(), 0);
        cb->setVertexInput(0, 1, &vbufBinding);
        cb->draw(4);
    }
}

void ShaderPass::releaseResources()
{
    qCDebug(lcShaderPass) << "ShaderPass::releaseResources() called, releasing all RHI resources";
    releaseRhiResources();
}

WarmShaderBakeResult warmShaderBakeCacheForPaths(const QString& vertexPath, const QString& fragmentPath,
                                                 const QStringList& includePaths, const QString& paramPreamble,
                                                 const QString& entryPrologue,
                                                 const QList<PhosphorShaders::EntryCandidate>& entryCandidates)
{
    WarmShaderBakeResult result;
    if (vertexPath.isEmpty() || fragmentPath.isEmpty()) {
        result.errorMessage = QStringLiteral("Vertex or fragment path is empty");
        return result;
    }
    // Capture mtimes BEFORE the reads so the cache key reflects the file
    // version we actually loaded (not whatever the file is at after the
    // open). Reading mtime after loadAndExpand opens a TOCTOU window where
    // a concurrent edit lands new mtime against old content in the cache.
    const qint64 vertMtime = QFileInfo(vertexPath).lastModified().toMSecsSinceEpoch();
    const qint64 fragMtime = QFileInfo(fragmentPath).lastModified().toMSecsSinceEpoch();
    QString err;
    QStringList vertIncludedPaths;
    QStringList fragIncludedPaths;
    const QString vertSource = ShaderCompiler::loadAndExpand(vertexPath, includePaths, &err, &vertIncludedPaths);
    if (vertSource.isEmpty()) {
        result.errorMessage = err.isEmpty() ? QStringLiteral("Failed to load vertex shader") : err;
        return result;
    }
    // Fragment: read raw, apply the T1.4 entry-point assembly, THEN expand —
    // identical to the live `loadFragmentShader`, so warm + live produce the
    // same pre-expansion source (and key) for an entry-only pack. For a
    // traditional pack (or the animation path with no scaffold) this is the
    // exact equivalent of the old `loadAndExpand(fragmentPath)`.
    QString fragRaw;
    {
        QFile fragFile(fragmentPath);
        if (!fragFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            result.errorMessage = QStringLiteral("Failed to open: ") + fragmentPath;
            return result;
        }
        fragRaw = QTextStream(&fragFile).readAll();
    }
    const QString fragAssembled = applyEntryAssembly(fragRaw, entryPrologue, entryCandidates);
    QString fragSource = ShaderCompiler::expandSource(fragAssembled, QFileInfo(fragmentPath).absolutePath(),
                                                      includePaths, &err, &fragIncludedPaths);
    if (fragSource.isEmpty()) {
        result.errorMessage = err.isEmpty() ? QStringLiteral("Failed to load fragment shader") : err;
        return result;
    }
    // Splice the same fragment-stage preamble the live `loadFragmentShader`
    // path applies (T1.1), so the SPIR-V this warm entry caches is byte-for-byte
    // what the live load would produce for the same key. Empty = no-op.
    fragSource = PhosphorShaders::spliceAfterVersion(fragSource, paramPreamble);
    // Fingerprint the includes NOW — immediately after the expansions that
    // read them — not after the compiles below. glslang can take hundreds of
    // milliseconds, and an include edited in that window would fingerprint
    // its new mtime against the old content just compiled, caching stale
    // SPIR-V under the new key. Matches the load-time fingerprinting the
    // live loadVertexShader / loadFragmentShader do.
    const QByteArray vertIncludeFp = includeFingerprint(vertIncludedPaths);
    const QByteArray fragIncludeFp = includeFingerprint(fragIncludedPaths);
    // Vertex stage gets the same splice the live compile applies (see the
    // in-node compile site) so the warm-baked SPIR-V stays byte-for-byte
    // what the live load produces for the same key.
    const QString splicedVertSource = PhosphorShaders::spliceAfterVersion(vertSource, paramPreamble);

    auto vertResult = ShaderCompiler::compile(splicedVertSource.toUtf8(), QShader::VertexStage);
    if (!vertResult.shader.isValid()) {
        result.errorMessage =
            vertResult.error.isEmpty() ? QStringLiteral("Vertex shader bake failed") : vertResult.error;
        return result;
    }
    auto fragResult = ShaderCompiler::compile(fragSource.toUtf8(), QShader::FragmentStage);
    if (!fragResult.shader.isValid()) {
        result.errorMessage =
            fragResult.error.isEmpty() ? QStringLiteral("Fragment shader bake failed") : fragResult.error;
        return result;
    }

    // The include fingerprints above key the entry so it matches what a
    // per-stage `loadVertexShader` / `loadFragmentShader` later computes —
    // without them, the warm-baked entry would key on {top-level path,
    // mtime} alone and diverge from the runtime bake's fingerprint-aware
    // key, producing a cache miss every first frame and erasing the
    // warm-bake's purpose.
    const QByteArray entryFp = entryScaffoldFingerprint(entryPrologue, entryCandidates);
    const QByteArray key = shaderCacheKey(vertexPath, vertMtime, vertIncludeFp, fragmentPath, fragMtime, fragIncludeFp,
                                          paramPreamble, entryFp);
    QMutexLocker lock(&filenameShaderCacheMutex());
    auto& cache = filenameShaderCache();
    if (cache.size() >= kShaderCacheMaxSize) {
        shaderCacheEvictOne();
    }
    cache[key] = ShaderCacheEntry{vertResult.shader, fragResult.shader};
    result.success = true;
    return result;
}

} // namespace PhosphorRendering
