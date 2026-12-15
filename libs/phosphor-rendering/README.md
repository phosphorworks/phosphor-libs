<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-rendering

phosphor-rendering runs per-frame shader passes via Qt RHI, with a Quick-free core target (`PhosphorRendering::Core`)
and a Qt Quick integration target (`PhosphorRendering::PhosphorRendering`). It supplies `ShaderPass`, `ShaderCompiler`,
`ShaderEffect`, `ShaderNodeRhi`, and the zone-aware UBO extension that overlays use.

## Responsibility

The built-in `ShaderEffect` of Qt Quick does not support multipass, render targets for each pass, custom UBO layouts,
or shader-file `#include`. This library splits that work into two targets:

- **`PhosphorRendering::Core` (`PhosphorRenderingCore`)** has no Qt Quick or Qt Svg dependency. It supplies:
  - **`ShaderPass`**, the Quick-free QRhi pass engine. It owns the QRhi pipeline, vertex and index buffers, and the
    uniform buffer object (UBO) driven by `IUboProfile` and `IUniformExtension`. It also manages texture bindings, an
    external slot-0 source texture override, an optional writable depth attachment, and multipass targets
    (`iChannel0..7` and ping-pong feedback). Callers drive `prepare()` and `render()` with an explicit `QRhi`,
    `QRhiCommandBuffer`, and `QRhiRenderTarget`.
  - **`ShaderCompiler`**, which compiles GLSL to SPIR-V at runtime with `Qt6::ShaderToolsPrivate` and caches compiled
    modules in memory and on disk.
- **`PhosphorRendering::PhosphorRendering`** builds on `PhosphorRendering::Core` for Qt Quick consumers:
  - **`ShaderNodeRhi`** is a thin `QSGRenderNode` adapter around `ShaderPass`. It handles `QQuickItem` liveness,
    `QSGTextureProvider` live texture pulls, and scene-graph viewport and scissor calculation.
  - **`ShaderEffect`** is a `QQuickItem` subclass that owns one `ShaderNodeRhi` and exposes shader sources and
    parameters as `Q_PROPERTY`s.
  - **`ZoneShaderNodeRhi`** and **`ZoneUniformExtension`** specialize the node for zone overlays with a labels texture
    binding and zone-array UBO tail.

## Key types

| Type | Target | Purpose |
|------|--------|---------|
| `PhosphorRendering::ShaderPass`           | `PhosphorRendering::Core` | Quick-free QRhi shader pass engine (single-pass and multipass) |
| `PhosphorRendering::ShaderCompiler`       | `PhosphorRendering::Core` | GLSL to SPIR-V pipeline with on-disk cache |
| `PhosphorRendering::ShaderEffect`         | `PhosphorRendering::PhosphorRendering` | `QQuickItem` you instantiate in QML |
| `PhosphorRendering::ShaderNodeRhi`        | `PhosphorRendering::PhosphorRendering` | `QSGRenderNode` adapter over `ShaderPass` |
| `PhosphorRendering::ZoneShaderNodeRhi`    | `PhosphorRendering::PhosphorRendering` | Zone-aware subclass: labels texture + zone counts in `BaseUniforms::appField0/1` |
| `PhosphorRendering::ZoneShaderUniforms`   | `PhosphorRendering::PhosphorRendering` | GLSL-matching UBO struct, with `MaxZones` and offset asserts, in `ZoneShaderCommon.h` |
| `PhosphorRendering::ZoneUniformExtension` | `PhosphorRendering::PhosphorRendering` | `IUniformExtension` writing zone rects, colors, params, and scale |

## Use

A non-Quick host (such as a compositor) links `PhosphorRendering::Core` and drives `ShaderPass` directly inside an
offscreen or render-target frame:

```cpp
PhosphorRendering::ShaderPass pass;
pass.loadVertexShader(vertPath);
pass.loadFragmentShader(fragPath);
pass.prepare(rhi, cb, renderTarget, drawRect, opacity);
cb->beginPass(renderTarget, Qt::black, {1.0f, 0});
pass.render(cb, renderTarget, drawRect);
cb->endPass();
```

Qt Quick consumers link `PhosphorRendering::PhosphorRendering`, register `ShaderEffect` (or a subclass) with
`qmlRegisterType()` under their own module URI, and instantiate it in QML:

```cpp
qmlRegisterType<PhosphorRendering::ShaderEffect>("MyApp.Shaders", 1, 0, "ShaderEffect");
```

```qml
import MyApp.Shaders 1.0

ShaderEffect {
    anchors.fill: parent
    shaderSource: "qrc:/shaders/neon-city/effect.frag"
    bufferShaderPaths: [
        "qrc:/shaders/neon-city/buffer.frag"
    ]

    customParams1: Qt.vector4d(0.7, 1.0, 0.35, 0.0)
    customColor1: "#3B82F6"
    customColor2: "#A855F7"
}
```

On the C++ side, `setUniformExtension()` attaches an `IUniformExtension` such as `ZoneUniformExtension`.

## Design notes

- **The item owns no GPU texture.** `ShaderPass` owns every `QRhiTexture` and does all uploads on the rendering thread.
  `ShaderEffect` keeps decoded CPU-side images and pushes them down during scene-graph sync.
- **Multipass is opt-in.** Single-pass shaders do not allocate offscreen targets. A non-empty `bufferShaderPaths` list
  enables the multipass path.
- **No direct GL calls.** All calls go through QRhi, so the same code runs on Vulkan, OpenGL, and Metal. Shaders use
  Vulkan-flavor GLSL 450.
- **The UBO is profile-driven.** `IUboProfile` owns the base layout (672-byte `BaseUniforms` by default), and
  `IUniformExtension` appends consumer-specific tail data.
- **Steady-state per-frame updates avoid heap allocations.** `ShaderEffect::setShaderParams()` decodes slot keys in one
  pass without temporary strings. `ShaderPass` stores consumer extra bindings in a fixed 32-slot bitmask array, reuses
  its audio-upload staging image, and avoids reallocating unchanged buffer path lists. `ZoneUniformExtension` clears
  only newly vacated tail slots and marks dirty only when a zone value changes.

## Dependencies

- `PhosphorRendering::Core`: `Qt6::Core`, `Qt6::Gui`, `Qt6::GuiPrivate`, `Qt6::ShaderToolsPrivate`,
  [`phosphor-shaders`](../phosphor-shaders/README.md)
- `PhosphorRendering::PhosphorRendering`: `PhosphorRendering::Core`, `Qt6::Quick`, `Qt6::Svg`

## See also

- [`phosphor-shaders`](../phosphor-shaders/README.md): `ShaderRegistry`, parameter metadata, wallpaper provider,
  include resolver.
- [`phosphor-animation`](../phosphor-animation/README.md): the animation-shader registry on top of the render node
  of this library.
