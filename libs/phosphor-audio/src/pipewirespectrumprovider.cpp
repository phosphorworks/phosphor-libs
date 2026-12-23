// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/AudioRingBuffer.h>
#include <PhosphorAudio/PipeWireSpectrumProvider.h>
#include <PhosphorAudio/SpectrumAnalyzer.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QFileInfo>
#include <QLatin1String>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QPointer>
#include <QString>
#include <QThread>
#include <QTimer>

#include <pipewire/pipewire.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/param/audio/raw.h>
#include <spa/param/format.h>
#include <spa/param/param.h>
#include <spa/pod/builder.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <span>

namespace PhosphorAudio {

Q_LOGGING_CATEGORY(lcPhosphorAudio, "phosphor.audio")

namespace {

std::once_flag g_pipeWireInitOnce;

void ensurePipeWireInit()
{
    std::call_once(g_pipeWireInitOnce, [] {
        pw_init(nullptr, nullptr);
    });
}

int timerIntervalMs(int framerate) noexcept
{
    const int safeRate = std::max(1, framerate);
    return std::max(1, 1000 / safeRate);
}

std::uint32_t clampSampleRate(std::uint32_t rate) noexcept
{
    const std::uint32_t effective = (rate == 0) ? SpectrumAnalyzer::kDefaultSampleRate : rate;
    return std::clamp(effective, SpectrumAnalyzer::kMinSampleRate, SpectrumAnalyzer::kMaxSampleRate);
}

bool hasDefaultPipeWireSocket()
{
    // If PIPEWIRE_REMOTE is explicitly configured, let libpipewire resolve it
    // (it supports absolute paths, alternate socket names, and comma lists).
    const char* remote = std::getenv("PIPEWIRE_REMOTE");
    if (remote && remote[0] != '\0') {
        return true;
    }

    const char* runtimeDir = std::getenv("PIPEWIRE_RUNTIME_DIR");
    if (!runtimeDir || runtimeDir[0] == '\0') {
        runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    }
    if (!runtimeDir || runtimeDir[0] == '\0') {
        return false;
    }

    const QString socketPath = QString::fromLocal8Bit(runtimeDir) + QStringLiteral("/pipewire-0");
    return QFileInfo::exists(socketPath);
}

} // namespace

class PipeWireSpectrumProvider::Private
{
public:
    explicit Private(PipeWireSpectrumProvider* owner)
        : q(owner)
        , timer(owner)
    {
        timer.setTimerType(Qt::PreciseTimer);
    }

    static pw_core_events makeCoreEvents() noexcept
    {
        pw_core_events events{};
        events.version = PW_VERSION_CORE_EVENTS;
        events.error = &Private::onCoreError;
        return events;
    }

    static pw_stream_events makeStreamEvents() noexcept
    {
        pw_stream_events events{};
        events.version = PW_VERSION_STREAM_EVENTS;
        events.state_changed = &Private::onStreamStateChanged;
        events.param_changed = &Private::onParamChanged;
        events.process = &Private::onProcess;
        return events;
    }

    void teardownPipeWire() noexcept
    {
        if (!loop) {
            return;
        }

        if (loopStarted) {
            pw_thread_loop_lock(loop);
        }

        // Disconnect and destroy the stream first so PipeWire synchronizes with
        // the RT data-loop thread and unlinks stream listeners safely.
        if (stream) {
            (void)pw_stream_disconnect(stream);
            pw_stream_destroy(stream);
            stream = nullptr;
        }
        streamListener = {};

        if (core) {
            spa_hook_remove(&coreListener);
            pw_core_disconnect(core);
            core = nullptr;
        }
        coreListener = {};

        // Unlock and stop the thread loop before destroying context and loop.
        if (loopStarted) {
            pw_thread_loop_unlock(loop);
            pw_thread_loop_stop(loop);
            loopStarted = false;
        }

        if (context) {
            pw_context_destroy(context);
            context = nullptr;
        }

        pw_thread_loop_destroy(loop);
        loop = nullptr;
        streamStreaming.store(false, std::memory_order_release);
    }

    static void onCoreError(void* data, uint32_t id, int seq, int res, const char* message)
    {
        Q_UNUSED(seq);
        auto* self = static_cast<Private*>(data);
        if (!self) {
            return;
        }

        const QString errText = (message && message[0] != '\0') ? QString::fromUtf8(message)
                                                                : QStringLiteral("PipeWire core error (%1)").arg(res);

        if (id != PW_ID_CORE && res != -EPIPE) {
            qCWarning(lcPhosphorAudio) << "Non-fatal PipeWire object error on id" << id << "res" << res << errText;
            return;
        }

        const std::uint64_t gen = self->sessionGeneration.load(std::memory_order_acquire);
        const QPointer<PipeWireSpectrumProvider> guard(self->q);
        QMetaObject::invokeMethod(
            self->q,
            [guard, gen, errText]() {
                if (guard) {
                    guard->handleStreamFailure(gen, errText);
                }
            },
            Qt::QueuedConnection);
    }

    static void onStreamStateChanged(void* data, enum pw_stream_state oldState, enum pw_stream_state state,
                                     const char* error)
    {
        Q_UNUSED(oldState);
        auto* self = static_cast<Private*>(data);
        if (!self) {
            return;
        }

        self->streamStreaming.store(state == PW_STREAM_STATE_STREAMING, std::memory_order_release);

        if (state != PW_STREAM_STATE_ERROR) {
            return;
        }

        const QString errText = (error && error[0] != '\0')
            ? QString::fromUtf8(error)
            : QStringLiteral("PipeWire capture stream entered error state.");
        const std::uint64_t gen = self->sessionGeneration.load(std::memory_order_acquire);
        const QPointer<PipeWireSpectrumProvider> guard(self->q);
        QMetaObject::invokeMethod(
            self->q,
            [guard, gen, errText]() {
                if (guard) {
                    guard->handleStreamFailure(gen, errText);
                }
            },
            Qt::QueuedConnection);
    }

    static void onParamChanged(void* data, uint32_t id, const struct spa_pod* param)
    {
        auto* self = static_cast<Private*>(data);
        if (!self || !param || id != SPA_PARAM_Format) {
            return;
        }

        spa_audio_info_raw info{};
        if (spa_format_audio_raw_parse(param, &info) < 0) {
            return;
        }
        if (info.format != SPA_AUDIO_FORMAT_F32) {
            return;
        }
        if (info.rate > 0) {
            self->negotiatedSampleRate.store(clampSampleRate(info.rate), std::memory_order_release);
        }
        if (info.channels > 0) {
            self->negotiatedChannels.store(info.channels, std::memory_order_release);
        }
    }

    // Real-time PipeWire audio callback thread: strictly zero heap allocations,
    // zero locks, and zero Qt calls.
    static void onProcess(void* data) noexcept
    {
        auto* self = static_cast<Private*>(data);
        if (!self || !self->stream) {
            return;
        }

        pw_buffer* pwBuf = pw_stream_dequeue_buffer(self->stream);
        if (!pwBuf) {
            return;
        }

        spa_buffer* spaBuf = pwBuf->buffer;
        if (spaBuf && spaBuf->datas && spaBuf->n_datas > 0) {
            const spa_data& d0 = spaBuf->datas[0];
            if (d0.chunk && (d0.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) == 0) {
                const std::uint32_t channels = self->negotiatedChannels.load(std::memory_order_acquire);
                const std::int32_t rawStride = d0.chunk->stride;
                const std::size_t minFrameBytes = static_cast<std::size_t>(channels) * sizeof(float);

                bool strideValid = (channels > 0) && (rawStride >= 0);
                std::size_t frameStrideBytes = minFrameBytes;
                if (strideValid && rawStride > 0) {
                    frameStrideBytes = static_cast<std::size_t>(rawStride);
                    if (frameStrideBytes < minFrameBytes || (frameStrideBytes % sizeof(float)) != 0) {
                        strideValid = false;
                    }
                }

                if (strideValid && (d0.chunk->flags & SPA_CHUNK_FLAG_EMPTY) != 0) {
                    // Push bounded silence without reading d0.data.
                    constexpr std::size_t kMaxSilenceFrames = 1024;
                    std::size_t silenceFrames = (d0.chunk->size > 0 && frameStrideBytes > 0)
                        ? std::min<std::size_t>(d0.chunk->size / frameStrideBytes, kMaxSilenceFrames)
                        : 0;
                    if (silenceFrames > 0) {
                        constexpr std::array<float, 1024> kZeroChunk{};
                        constexpr std::size_t kChunkFrames = kZeroChunk.size() / 2;
                        while (silenceFrames > 0) {
                            const std::size_t count = std::min(silenceFrames, kChunkFrames);
                            (void)self->ringBuffer.pushInterleavedStereo(
                                std::span<const float>(kZeroChunk.data(), count * 2));
                            silenceFrames -= count;
                        }
                    }
                } else if (strideValid && d0.data && d0.chunk->size > 0) {
                    const std::uint32_t offset = d0.chunk->offset;
                    const std::uint32_t maxSize = d0.maxsize;
                    if (offset < maxSize) {
                        const std::uint32_t clampedSize = std::min(d0.chunk->size, maxSize - offset);
                        const auto* bytePtr = static_cast<const std::uint8_t*>(d0.data) + offset;
                        const bool aligned = (reinterpret_cast<std::uintptr_t>(bytePtr) % alignof(float)) == 0;

                        if (aligned && channels == 2 && frameStrideBytes == 2 * sizeof(float)) {
                            const std::size_t totalFrames = static_cast<std::size_t>(clampedSize) / frameStrideBytes;
                            const auto* samples = reinterpret_cast<const float*>(bytePtr);
                            (void)self->ringBuffer.pushInterleavedStereo(
                                std::span<const float>(samples, totalFrames * 2));
                        } else if (aligned && frameStrideBytes > 0) {
                            std::array<float, 1024> stereoChunk;
                            constexpr std::size_t kChunkFrames = stereoChunk.size() / 2;
                            const std::size_t totalFrames = static_cast<std::size_t>(clampedSize) / frameStrideBytes;
                            std::size_t frame = 0;
                            while (frame < totalFrames) {
                                const std::size_t count = std::min(totalFrames - frame, kChunkFrames);
                                if (channels == 1) {
                                    for (std::size_t i = 0; i < count; ++i) {
                                        const auto* frameSamples =
                                            reinterpret_cast<const float*>(bytePtr + (frame + i) * frameStrideBytes);
                                        const float s = frameSamples[0];
                                        stereoChunk[i * 2] = s;
                                        stereoChunk[i * 2 + 1] = s;
                                    }
                                } else {
                                    for (std::size_t i = 0; i < count; ++i) {
                                        const auto* frameSamples =
                                            reinterpret_cast<const float*>(bytePtr + (frame + i) * frameStrideBytes);
                                        stereoChunk[i * 2] = frameSamples[0];
                                        stereoChunk[i * 2 + 1] = frameSamples[1];
                                    }
                                }
                                (void)self->ringBuffer.pushInterleavedStereo(
                                    std::span<const float>(stereoChunk.data(), count * 2));
                                frame += count;
                            }
                        }
                    }
                }
            }
        }

        pw_stream_queue_buffer(self->stream, pwBuf);
    }

    static const pw_core_events kCoreEvents;
    static const pw_stream_events kStreamEvents;

    PipeWireSpectrumProvider* q = nullptr;
    QTimer timer;

    pw_thread_loop* loop = nullptr;
    pw_context* context = nullptr;
    pw_core* core = nullptr;
    pw_stream* stream = nullptr;
    spa_hook coreListener{};
    spa_hook streamListener{};
    bool loopStarted = false;

    AudioRingBuffer ringBuffer;
    std::array<float, 4096> drainScratch{};
    std::array<float, 4096> silenceScratch{};
    SpectrumAnalyzer analyzer;
    SpectrumOptions options;
    QVector<float> spectrum;
    std::uint32_t emptyTicks = 0;
    bool running = false;

    std::atomic<std::uint64_t> sessionGeneration{0};
    std::atomic<std::uint32_t> negotiatedSampleRate{SpectrumAnalyzer::kDefaultSampleRate};
    std::atomic<std::uint32_t> negotiatedChannels{2};
    std::atomic<bool> streamStreaming{false};
};

const pw_core_events PipeWireSpectrumProvider::Private::kCoreEvents =
    PipeWireSpectrumProvider::Private::makeCoreEvents();
const pw_stream_events PipeWireSpectrumProvider::Private::kStreamEvents =
    PipeWireSpectrumProvider::Private::makeStreamEvents();

PipeWireSpectrumProvider::PipeWireSpectrumProvider(QObject* parent)
    : IAudioSpectrumProvider(parent)
    , d(std::make_unique<Private>(this))
{
    connect(&d->timer, &QTimer::timeout, this, &PipeWireSpectrumProvider::onTick);
}

PipeWireSpectrumProvider::~PipeWireSpectrumProvider()
{
    stop();
    if (thread() == QThread::currentThread()) {
        QCoreApplication::removePostedEvents(this);
    }
}

SpectrumOptions PipeWireSpectrumProvider::normalizedOptions(SpectrumOptions options)
{
    return SpectrumAnalyzer::normalizedOptions(std::move(options));
}

bool PipeWireSpectrumProvider::isAvailable() const
{
    if (d->running) {
        return true;
    }
    if (!hasDefaultPipeWireSocket()) {
        return false;
    }

    ensurePipeWireInit();
    pw_loop* probeLoop = pw_loop_new(nullptr);
    if (!probeLoop) {
        return false;
    }
    pw_context* probeContext = pw_context_new(probeLoop, nullptr, 0);
    if (!probeContext) {
        pw_loop_destroy(probeLoop);
        return false;
    }
    pw_core* probeCore = pw_context_connect(probeContext, nullptr, 0);
    const bool connected = (probeCore != nullptr);
    if (probeCore) {
        pw_core_disconnect(probeCore);
    }
    pw_context_destroy(probeContext);
    pw_loop_destroy(probeLoop);
    return connected;
}

void PipeWireSpectrumProvider::start()
{
    if (d->running) {
        return;
    }

    d->sessionGeneration.fetch_add(1, std::memory_order_acq_rel);

    if (!hasDefaultPipeWireSocket()) {
        Q_EMIT errorOccurred(QStringLiteral("PipeWire daemon is not available."));
        return;
    }

    ensurePipeWireInit();

    d->loop = pw_thread_loop_new("phosphor-audio", nullptr);
    if (!d->loop) {
        Q_EMIT errorOccurred(QStringLiteral("Failed to create PipeWire thread loop."));
        return;
    }

    d->context = pw_context_new(pw_thread_loop_get_loop(d->loop), nullptr, 0);
    if (!d->context) {
        d->teardownPipeWire();
        Q_EMIT errorOccurred(QStringLiteral("Failed to create PipeWire context."));
        return;
    }

    d->core = pw_context_connect(d->context, nullptr, 0);
    if (!d->core) {
        d->teardownPipeWire();
        Q_EMIT errorOccurred(QStringLiteral("Failed to connect to PipeWire daemon."));
        return;
    }
    d->coreListener = {};
    pw_core_add_listener(d->core, &d->coreListener, &Private::kCoreEvents, d.get());

    pw_properties* props =
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Music",
                          PW_KEY_STREAM_CAPTURE_SINK, "true", PW_KEY_NODE_NAME, "phosphor-audio-spectrum", nullptr);
    if (!props) {
        d->teardownPipeWire();
        Q_EMIT errorOccurred(QStringLiteral("Failed to allocate PipeWire stream properties."));
        return;
    }
    if (d->options.inputSource != QLatin1String("auto")) {
        const QByteArray targetUtf8 = d->options.inputSource.toUtf8();
        pw_properties_set(props, PW_KEY_TARGET_OBJECT, targetUtf8.constData());
    }

    d->stream = pw_stream_new(d->core, "phosphor-audio-spectrum", props);
    if (!d->stream) {
        d->teardownPipeWire();
        Q_EMIT errorOccurred(QStringLiteral("Failed to create PipeWire capture stream."));
        return;
    }
    d->streamListener = {};
    pw_stream_add_listener(d->stream, &d->streamListener, &Private::kStreamEvents, d.get());

    std::array<std::uint8_t, 1024> podBuffer{};
    spa_pod_builder builder{};
    builder.data = podBuffer.data();
    builder.size = static_cast<std::uint32_t>(podBuffer.size());

    spa_audio_info_raw rawInfo{};
    rawInfo.format = SPA_AUDIO_FORMAT_F32;
    rawInfo.channels = 2;
    rawInfo.position[0] = SPA_AUDIO_CHANNEL_FL;
    rawInfo.position[1] = SPA_AUDIO_CHANNEL_FR;

    const spa_pod* params[1];
    params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &rawInfo);
    if (!params[0]) {
        d->teardownPipeWire();
        Q_EMIT errorOccurred(QStringLiteral("Failed to build PipeWire audio format parameters."));
        return;
    }

    const auto flags = static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS
                                                    | PW_STREAM_FLAG_RT_PROCESS);
    const int connectRc = pw_stream_connect(d->stream, PW_DIRECTION_INPUT, PW_ID_ANY, flags, params, 1);
    if (connectRc < 0) {
        d->teardownPipeWire();
        Q_EMIT errorOccurred(QStringLiteral("Failed to connect PipeWire capture stream (%1).").arg(connectRc));
        return;
    }

    d->ringBuffer.clear();
    d->negotiatedSampleRate.store(SpectrumAnalyzer::kDefaultSampleRate, std::memory_order_release);
    d->negotiatedChannels.store(2, std::memory_order_release);
    d->streamStreaming.store(false, std::memory_order_release);
    d->emptyTicks = 0;
    d->analyzer.configure(d->options, SpectrumAnalyzer::kDefaultSampleRate);
    d->spectrum.fill(0.0f, d->options.barCount);

    const int startRc = pw_thread_loop_start(d->loop);
    if (startRc < 0) {
        d->teardownPipeWire();
        d->spectrum.clear();
        Q_EMIT errorOccurred(QStringLiteral("Failed to start PipeWire thread loop (%1).").arg(startRc));
        return;
    }

    d->loopStarted = true;
    d->running = true;
    d->timer.start(timerIntervalMs(d->options.framerate));
    Q_EMIT runningChanged(true);
}

void PipeWireSpectrumProvider::stop()
{
    d->timer.stop();
    d->sessionGeneration.fetch_add(1, std::memory_order_acq_rel);

    const bool wasRunning = d->running;
    d->running = false;
    d->emptyTicks = 0;
    d->teardownPipeWire();
    d->ringBuffer.clear();
    d->analyzer.reset();
    d->spectrum.clear();

    if (wasRunning) {
        Q_EMIT runningChanged(false);
    }
}

bool PipeWireSpectrumProvider::isRunning() const
{
    return d->running;
}

SpectrumOptions PipeWireSpectrumProvider::options() const
{
    return d->options;
}

void PipeWireSpectrumProvider::setOptions(const SpectrumOptions& options)
{
    const SpectrumOptions normalized = normalizedOptions(options);
    if (d->options == normalized) {
        return;
    }

    const bool targetChanged = (d->options.inputSource != normalized.inputSource);
    d->options = normalized;

    if (!d->running) {
        return;
    }

    if (targetChanged) {
        const QPointer<PipeWireSpectrumProvider> self(this);
        stop();
        if (!self) {
            return;
        }
        start();
        return;
    }

    const std::uint32_t currentRate = clampSampleRate(d->negotiatedSampleRate.load(std::memory_order_acquire));
    d->analyzer.configure(d->options, currentRate);
    d->spectrum.fill(0.0f, d->options.barCount);
    d->timer.setInterval(timerIntervalMs(d->options.framerate));
}

QVector<float> PipeWireSpectrumProvider::spectrum() const
{
    return d->spectrum;
}

std::span<const float> PipeWireSpectrumProvider::spectrumSpan() const noexcept
{
    if (!d->running) {
        return {};
    }
    return d->analyzer.spectrumSpan();
}

void PipeWireSpectrumProvider::onTick()
{
    if (!d->running) {
        return;
    }

    const std::uint32_t negotiatedRate = clampSampleRate(d->negotiatedSampleRate.load(std::memory_order_acquire));
    if (negotiatedRate != d->analyzer.sampleRate()) {
        d->analyzer.configure(d->options, negotiatedRate);
    }

    // Cap per-tick draining to one full ring capacity so a flooded producer
    // cannot starve the Qt event loop or stop().
    const std::size_t maxBatches = (d->ringBuffer.capacityFrames() / (d->drainScratch.size() / 2)) + 1;
    std::size_t drainedFrames = 0;
    for (std::size_t batch = 0; batch < maxBatches; ++batch) {
        const std::size_t framesRead = d->ringBuffer.popInterleavedStereo(d->drainScratch);
        if (framesRead == 0) {
            break;
        }
        drainedFrames += framesRead;
        d->analyzer.pushInterleavedStereo(std::span<const float>(d->drainScratch.data(), framesRead * 2));
    }

    if (drainedFrames > 0) {
        d->emptyTicks = 0;
    } else {
        ++d->emptyTicks;
    }

    // Feed zero frames when no audio arrived and either the PipeWire stream is
    // paused/suspended or ~100 ms of empty ticks elapsed so bars decay cleanly.
    const std::uint32_t graceTicks = static_cast<std::uint32_t>(std::max(1, (d->options.framerate + 9) / 10));
    if (drainedFrames == 0 && (!d->streamStreaming.load(std::memory_order_acquire) || d->emptyTicks >= graceTicks)) {
        const std::size_t silenceFrames = std::clamp<std::size_t>(
            d->analyzer.sampleRate() / static_cast<std::uint32_t>(std::max(1, d->options.framerate)), 1,
            d->silenceScratch.size() / 2);
        d->analyzer.pushInterleavedStereo(std::span<const float>(d->silenceScratch.data(), silenceFrames * 2));
    }

    const std::span<const float> bars = d->analyzer.computeFrame();
    if (d->spectrum.size() != static_cast<qsizetype>(bars.size())) {
        d->spectrum.resize(static_cast<qsizetype>(bars.size()));
    }
    if (!bars.empty()) {
        std::copy_n(bars.data(), bars.size(), d->spectrum.data());
    }
    Q_EMIT spectrumUpdated(d->spectrum);
}

void PipeWireSpectrumProvider::handleStreamFailure(std::uint64_t generation, const QString& message)
{
    if (!d->running || d->sessionGeneration.load(std::memory_order_acquire) != generation) {
        return;
    }
    qCWarning(lcPhosphorAudio) << "PipeWire capture stream failed:" << message;
    stop();
    Q_EMIT errorOccurred(message);
}

} // namespace PhosphorAudio
