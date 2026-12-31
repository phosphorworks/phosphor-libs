<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-wayland

phosphor-wayland connects Qt windows to the Wayland layer-shell. It has a custom QPA plugin that shows `QWindow`s
as `zwlr_layer_shell_v1` surfaces. It also has the `LayerSurface` Qt wrapper, which gives anchors, exclusive zone,
margins and keyboard interactivity as `Q_PROPERTY`s.

## Responsibility

The standard QPA plugins of Qt (`wayland`, `xcb`) make desktop-level windows. Overlays such as zone outlines,
snap-assist previews and shader wallpapers must be on a **layer-shell surface**. Such a surface needs anchor,
margin, exclusive-zone and keyboard-interactivity settings for each surface, and the usual Qt surface API does not
give them.

`phosphor-wayland` is the lowest level of the stack:

- **A custom QPA plugin** (`phosphorwayland`). To load it, set `QT_WAYLAND_SHELL_INTEGRATION=phosphorwayland`
  before `QGuiApplication`. It hosts a `QQuickWindow` on a `wlr-layer-shell-v1` surface.
- **`LayerSurface`**, the Qt wrapper around a layer-shell role. The API is only Qt. Callers get `QObject` and
  `Q_PROPERTY`s and never see Wayland types. The wrapper talks to the QPA plugin through a small set of dynamic
  property keys (`LayerSurfaceProps::*`). Thus a build that does not link this library can still construct a
  `QWindow` with the same properties, and the plugin reads them.
- **`registerLayerShellPlugin()`**, a helper for `main()`. It sets the QPA environment variable when a Wayland
  compositor runs, and restores it when Qt has read it. It keeps an existing `QT_WAYLAND_SHELL_INTEGRATION`, so that a
  developer can override it for debugging. For compositors such as COSMIC that do not set `WAYLAND_DISPLAY`, it falls
  back to a check of `XDG_RUNTIME_DIR/wayland-{0,1}`.

[`phosphor-layer`](../phosphor-layer/README.md) is one level higher. It supplies the policy layer (roles, the
surface registry for each screen, the topology coordinator). Application code usually uses `phosphor-layer` or
[`phosphor-surfaces`](../phosphor-surfaces/README.md). It touches this library only through
`registerLayerShellPlugin()` at startup.

## Key types

| Type | Purpose |
|------|---------|
| `PhosphorWayland::LayerSurface`            | `QObject` wrapper around a `zwlr_layer_shell_v1` surface, with a `Q_PROPERTY` for layer, anchors, exclusive zone, keyboard, scope, screen and margins. `letCompositorChooseScreen()` requests no output |
| `PhosphorWayland::LayerSurface::Layer`     | Background / Bottom / Top / Overlay |
| `PhosphorWayland::LayerSurface::Anchors`   | `Q_FLAGS` of `AnchorTop / Bottom / Left / Right`, and the `AnchorAll` constant for full-screen anchors |
| `PhosphorWayland::LayerSurface::KeyboardInteractivity` | None / Exclusive / OnDemand |
| `PhosphorWayland::LayerSurfaceProps`       | Property-key constants for `LayerSurface` ↔ QPA plugin |
| `PhosphorWayland::registerLayerShellPlugin`| Setup of the environment variable before `QGuiApplication` |
| `PhosphorWayland::addCompositorLostCallback` / `removeCompositorLostCallback` | Process-wide subscription to the global removal of `zwlr_layer_shell_v1` (one-shot, thread-safe) |
| `PhosphorWayland::BackgroundEffect`        | Compositor blur behind a region of a window (`ext-background-effect-v1`). `blurSupported` says if the compositor applies it. The region has no effect until the compositor applies it |
| `PhosphorWayland::ClipboardDevice`         | The clipboard over `ext-data-control-v1` or the older `wlr-data-control`. `read()` has an id, a size limit and `cancelRead()`. `clearSelection()` takes only the own selection away |
| `PhosphorWayland::DragOfferReader`         | Reads what another program drags over a window, before the drop and in a thread. Each read has an id, a size limit and exactly one answer |
| `PhosphorWayland::OutputPowerManager`      | Per-output DPMS power control over `zwlr_output_power_manager_v1`. Tracks outputs across hotplug, reports `Mode::On` or `Mode::Off`, and sends `set_mode` requests |
| `PhosphorWayland::XdgActivation`           | Activation tokens over `xdg-activation-v1`, for a program that starts or wakes another program. A request carries the app ID, the surface and the serial of the input event, and a `QFuture<QString>` gives the token. It works with any Qt Wayland shell integration |
| `PhosphorWayland::ExtForeignToplevelList` / `ExtForeignToplevelHandle` | Lists mapped toplevel windows over `ext-foreign-toplevel-list-v1` with atomic `done` updates, opaque identifiers, and raw handle access for capture sources |
| `PhosphorWayland::ExtImageCaptureSourceManager` / `ExtImageCaptureSource` | Creates RAII capture source handles for outputs and foreign toplevels over `ext-image-capture-source-v1` |
| `PhosphorWayland::ExtImageCopyCaptureManager` / `ExtImageCopyCaptureSession` / `ExtImageCopyCaptureFrame` | Captures outputs and toplevels over `ext-image-copy-capture-v1` with SHM and DMA-BUF constraint negotiation, frame metadata, and renegotiation |
| `PhosphorWayland::ShmBuffer`               | Move-only RAII `wl_shm` shared-memory buffer backed by sealed `memfd`, with format selection and `QImage` readback |

## Use

Register the plugin before `QGuiApplication`. Then build a layer surface in the usual Qt style:

```cpp
#include <PhosphorWayland/LayerShellPluginLoader.h>
#include <PhosphorWayland/LayerSurface.h>

int main(int argc, char** argv) {
    PhosphorWayland::registerLayerShellPlugin();   // safe no-op on non-Wayland sessions
    QGuiApplication app(argc, argv);

    using namespace PhosphorWayland;
    // Attach a LayerSurface to a QWindow BEFORE the first show(). The
    // surface drives the QPA plugin via dynamic properties on the window.
    QWindow window;
    auto* surface = LayerSurface::get(&window);   // factory; never `new LayerSurface`
    surface->setLayer(LayerSurface::LayerOverlay);
    surface->setAnchors(LayerSurface::AnchorAll);
    surface->setKeyboardInteractivity(LayerSurface::KeyboardInteractivityOnDemand);
    surface->setScope(QStringLiteral("zone-overlay"));
    surface->setScreen(QGuiApplication::primaryScreen());
    surface->setMargins(QMargins(8, 8, 8, 8));
    window.show();
    return app.exec();
}
```

### Read a drag before the drop

`QMimeData::data()` of a drag waits for the other program in the GUI thread. `DragOfferReader` reads the same offer in a
thread. Make one reader for each window, and call `read()` when the drag enters:

```cpp
// m_reader is a PhosphorWayland::DragOfferReader for the window of this item.
void Item::dragEnterEvent(QDragEnterEvent* event) {
    m_list.reset();
    const auto id = m_reader.read(*event, QStringLiteral("text/uri-list"), 1024 * 1024);
    m_readId = id.value_or(0);   // 0: refuse this drag, and show nothing for it
    event->setAccepted(id.has_value());
}
```

Refuse the moves until `readFinished()` gives the list, and accept them with `Qt::CopyAction` after that. Use the list
only while `isReadOf(m_readId, *event)` is true. Qt can lose the leave and the next enter when a modal window opens in a
drag, and the old list would then stand for another drag.

Also call `answerOnlyCopy()` in the handler of each enter and each move that you accept as a copy. Qt always answers
with all actions of the source, and only prefers "copy". A compositor that follows the preferred action of the target
then tells the source "copy". A compositor that looks at the keys first tells it "move" while the user holds Shift, and
the source can delete its files. After `answerOnlyCopy()`, the only possible action is "copy".

These rules and limits apply:

- **It works only with the exact version of Qt that the library was built with.** Qt has no public function for the
  offer, so the library uses a private member. After an update of Qt, build the library again. Until then,
  `isSupported()` is false, each `read()` gives a reason, and the log has one warning for each run of the program.
- **A source that allows no copy gets no read.** Qt answers "move" to such a source, also when the window asked for a
  copy, and the source can then delete its files. Refuse the drag.
- **`answerOnlyCopy()` leaves a short gap.** Qt repeats its own answer after each move that the window accepts, and
  sends it before the one of this class. A release between the two can still make the source hear "move". In a test on
  one machine, with the protocol log on, the second answer followed 66 of 66 times. It came after 0.16 ms (median), and
  after 0.25 ms at most. Qt has no public function that closes the gap. Check this point first before you use the
  class on a compositor that does not follow the preferred action of the target.
- **`End::Complete` does not prove that the list is whole.** A source that stops in the middle also closes the pipe.
  Before you move or delete the files of a list, ask `endsWithLineEnd()`. It is false for a list that was cut in a
  line. It is also false for each list of Chromium, which does not end its last line. A list that was cut exactly
  between two lines gives true, and nothing shows that a part is missing.
- **The read has no time limit.** It ends with the drag, with the window or with `cancel()`.
- **Do not also call `data()`, `text()` or `urls()` of the `QMimeData`.** Qt then asks the source a second time, and
  waits in the GUI thread. `formats()` and `hasFormat()` are safe.
- **The types have the names of the source.** Qt shows `text/x-moz-url` as `text/uri-list`, and
  `text/plain;charset=utf-8` as `text/plain`. `read()` does not, so a source with only `text/x-moz-url` gives no list.
- **The files of a sandboxed program can have other paths.** Such a source can also offer
  `application/vnd.portal.filetransfer`. Qt asks the portal for the real paths then, and this class does not.

## Design notes

- **The API is only Qt.** No Wayland types come through `LayerSurface`. Callers see `QMargins`, `QScreen*` and Qt
  enums. The QPA plugin reads the dynamic properties on the `QWindow` below and drives `wl_layer_shell` itself.
- **The environment variable is for one process.** Qt loads the plugin through its standard QPA discovery, and only an
  environment variable selects it. A Qt program that inherits the variable does not find the plugin, and stops or
  falls back to X11. The library therefore restores the value of the session before the `QGuiApplication` constructor
  returns, and an app does nothing for the programs that it starts. Qt reads the variable once, and not again when it
  reconnects. With `QT_WAYLAND_DONT_CHECK_SHELL_INTEGRATION`, Qt reads it at the first window, and the library
  restores it then.
- **The check for a running compositor is conservative.** `WAYLAND_DISPLAY` proves that a compositor runs. The
  library does not use `XDG_SESSION_TYPE`, because it can be `wayland` in SSH sessions or before the compositor
  starts. The fallback checks `$XDG_RUNTIME_DIR/wayland-{0,1}` for COSMIC and for socket-activation setups that do
  not set `WAYLAND_DISPLAY`.
- **Compositor loss is public.** The QPA plugin watches `wl_registry::global_remove` for `zwlr_layer_shell_v1`. It
  sends the event through `PhosphorWayland::addCompositorLostCallback` (see `<PhosphorWayland/CompositorLost.h>`).
  The broadcaster fires one time for each process, and it accepts a registration before `QGuiApplication`. The
  default `PhosphorWaylandTransport` in [`phosphor-layer`](../phosphor-layer/README.md) subscribes through this
  interface. Thus a compositor crash during a session fires the transport callbacks, in addition to the existing
  clean-exit `aboutToQuit` path.

## Dependencies

- `QtCore`, `QtGui`
- `wayland-client`, `Qt6::WaylandClientPrivate`, and the protocols vendored in `protocols/` (wlr-layer-shell,
  ext-session-lock, ext-background-effect and the others)

The generated protocol code is compiled into the library and the QPA plugin, so each protocol's license notice
(MIT or HPND-sell-variant) ships with them, as `LICENSE.wayland-protocols` beside the other notices of the library tree
(see "Install" in the repository README).

## See also

- [`phosphor-layer`](../phosphor-layer/README.md): the policy layer (roles, registry for each screen, topology coordinator) on `LayerSurface`.
- [`phosphor-surfaces`](../phosphor-surfaces/README.md): a higher-level surface manager with QML and Vulkan wiring.
- [`phosphor-shaders`](../phosphor-shaders/README.md): shader-domain headers (`BaseUniforms`, `IUniformExtension`, `ShaderRegistry`).
