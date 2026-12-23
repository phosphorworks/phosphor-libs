// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorAudio/IAudioSpectrumProvider.h>

#include <QVector>

#include <cstdint>
#include <memory>
#include <span>

namespace PhosphorAudio {

/**
 * @brief Native PipeWire audio spectrum provider.
 *
 * Captures desktop audio from the default sink monitor or an explicit target
 * node via libpipewire on a dedicated thread loop. Transfers interleaved
 * stereo PCM through a lock-free SPSC ring buffer with zero allocations or
 * locks on the audio thread. Computes normalized [0.0, 1.0] spectrum frames on
 * the Qt thread through SpectrumAnalyzer.
 *
 * All libpipewire types stay hidden behind a private implementation pointer so
 * consumers do not depend on PipeWire headers transitively.
 */
class PHOSPHORAUDIO_EXPORT PipeWireSpectrumProvider : public IAudioSpectrumProvider
{
    Q_OBJECT

public:
    explicit PipeWireSpectrumProvider(QObject* parent = nullptr);
    ~PipeWireSpectrumProvider() override;

    /// Clamp and sanitize an option set to canonical AudioDefaults bounds.
    /// Clamps numeric ranges and rounds odd bar counts up to even. Strips
    /// non-printable characters from inputSource and coerces empty or
    /// whitespace-only values to "auto".
    [[nodiscard]] static SpectrumOptions normalizedOptions(SpectrumOptions options);

    bool isAvailable() const override;
    void start() override;
    void stop() override;
    bool isRunning() const override;

    SpectrumOptions options() const override;
    void setOptions(const SpectrumOptions& options) override;

    QVector<float> spectrum() const override;

    /// Zero-copy view over the latest spectrum bars, or empty while stopped.
    [[nodiscard]] std::span<const float> spectrumSpan() const noexcept;

private:
    void onTick();
    void handleStreamFailure(std::uint64_t generation, const QString& message);

    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorAudio
