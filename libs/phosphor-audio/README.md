<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-audio

phosphor-audio supplies an audio spectrum to audio-reactive shaders and overlays. Its bundled provider captures
desktop audio directly from PipeWire and computes normalized spectrum bars in-process.

## Responsibility

The library provides a low-latency audio spectrum feed for shader effects and QML overlays. It defines the
`IAudioSpectrumProvider` contract and bundles `PipeWireSpectrumProvider` with `AudioRingBuffer` and
`SpectrumAnalyzer`. Consumers upload the emitted bar vector or span into a shader UBO or texture.

## Key types

| Type | Purpose |
|------|---------|
| `PhosphorAudio::IAudioSpectrumProvider` | Provider contract: `start`, `stop`, `options()`/`setOptions()` (the full `SpectrumOptions` parameter set), and `spectrum()` snapshot. |
| `PhosphorAudio::PipeWireSpectrumProvider` | Captures the default desktop sink monitor or an explicit `inputSource` target via `libpipewire` on a thread loop and emits `[0.0, 1.0]` bars. |
| `PhosphorAudio::SpectrumAnalyzer` | QObject-free C++23 radix-2 FFT and logarithmic frequency-band analyzer with preallocated flat arrays and zero steady-state heap allocations. |
| `PhosphorAudio::AudioRingBuffer` | Lock-free single-producer single-consumer ring buffer for interleaved stereo `float` PCM frames with cache-line-aligned atomic indices. |
| `PhosphorAudio::SpectrumOptions` | Analysis and smoothing parameters. `AudioDefaults.h` defines the defaults and limits. |

## Use

```cpp
auto* provider = new PhosphorAudio::PipeWireSpectrumProvider(parent);
PhosphorAudio::SpectrumOptions options;
options.barCount = 64;
options.framerate = 60;
provider->setOptions(options);
QObject::connect(provider, &PhosphorAudio::IAudioSpectrumProvider::spectrumUpdated,
                 shaderEffect, &MyShader::setBars);
provider->start();
```

## Option limits

`PipeWireSpectrumProvider::normalizedOptions()` and `SpectrumAnalyzer::normalizedOptions()` clamp each option to these
limits from `AudioDefaults.h`. They also round an odd bar count up to the next even number and coerce an empty
`inputSource` to `"auto"`. Call either helper to see the values that the provider applies.

| Option | Default | Minimum | Maximum |
|--------|---------|---------|---------|
| `barCount` | 64 | 16 | 256 |
| `framerate` | 60 | 30 | 144 |
| `sensitivity` (percent) | 100 | 10 | 500 |
| `noiseReduction` | 77 | 0 | 100 |
| `lowerCutoffHz` (Hz) | 50 | 20 | 500 |
| `higherCutoffHz` (Hz) | 10000 | 1000 | 20000 |
| `extraSmoothing` | 0.5 | 0.0 | 0.95 |

## Design notes

- **Real-time audio safety.** The PipeWire `onProcess` callback runs on the real-time audio thread with zero heap
  allocations, zero locks, and zero Qt calls. It writes interleaved stereo samples into `AudioRingBuffer`, and a
  main-thread timer drains them into `SpectrumAnalyzer`.
- **Private PipeWire dependency.** `libpipewire-0.3` links privately behind a pimpl in `PipeWireSpectrumProvider`.
  Public headers stay free of PipeWire headers, so consumers link only `Qt6::Core`.
- **Graceful degradation.** `isAvailable()` returns false when no PipeWire daemon is reachable. Calling `start()`
  without a daemon emits `errorOccurred()` and leaves `isRunning()` false.

## Dependencies

- `QtCore`
- `libpipewire-0.3 >= 1.0.0` (private)

## See also

- [`phosphor-shaders`](../phosphor-shaders/README.md): the spectrum goes into shader UBOs through
  `IUniformExtension`.
- [`phosphor-rendering`](../phosphor-rendering/README.md): the host item that consumes the spectrum.
