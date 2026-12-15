<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-compositor

phosphor-compositor is the SDK for compositor hosts that integrate window placement. It supplies the typed host
interface, the asynchronous transport boundary, the shared placement handlers, and the pure decision helpers that a
compositor host uses.

## Responsibility

Window placement has two sides. The **placement runtime** owns layouts, zones, engines, and settings (either in a
daemon process or embedded in-process). The **compositor host** observes windows, applies geometry, and renders
overlays. This library provides the shared compositor-side primitives for that split.

A compositor host performs these steps:

1. Link `PhosphorCompositor::PhosphorCompositor`.
2. Implement `IHost` to expose generational `WindowId` and `OutputId` handles, flat snapshots, and geometry commands.
3. Provide an `IPlacementTransport` implementation (`DBusPlacementTransport` over D-Bus, or an in-process adapter).
4. Wire the shared handlers (`PlacementDragTracker`, `PlacementSnapAssistHandler`, `PlacementSnapHandler`,
   `PlacementScreenChangeHandler`, `PlacementTilingHandler`, and `DecorationManager`) to the host and transport.

This library does not render visuals or own compositor-specific caches. Each host renders its own overlays and
animations with `phosphor-rendering`, `phosphor-shaders`, and `phosphor-animation`.

## Key types

| Type | Purpose |
| --- | --- |
| `IHost` / `IHostObserver` / `HostTypes` | Typed compositor host interface with generational `WindowId` and `OutputId` handles and flat window and output snapshots. |
| `IPlacementTransport` / `TransportReply` | Asynchronous transport boundary between a compositor host and the placement runtime. |
| `DBusPlacementTransport` | Session-bus D-Bus implementation of `IPlacementTransport` for out-of-process compositor hosts. |
| `PlacementDragTracker` / `IPlacementDragObserver` | Host-agnostic interactive window drag tracker over `IHost` with monotonic-clock throttling and revert detection. |
| `PlacementSnapAssistHandler` | Host-agnostic Snap Assist continuation handler over `IHost` and `IPlacementTransport`. |
| `PlacementSnapHandler` | Host-agnostic snap-mode handler for focus-follows-mouse, pre-snap geometry, cancel, arrival parks, and minimize-float. |
| `PlacementScreenChangeHandler` / `IPlacementScreenChangeObserver` | Host-agnostic output-change debounce, evacuee capture, crossing deferral, and output-settle handler. |
| `PlacementTilingHandler` / `TilingBatchPlanner` | Host-agnostic tiling coordinator and `windowsTileRequested` batch planner over `IHost` and `IPlacementTransport`. |
| `DecorationManager` | Single owner of server-side title-bar state over `IHost` (acquire, release, veto, and restore). |
| `SnapAssistFilter` | Builds Snap Assist candidate lists from `IHost` snapshots. |
| `TilingStateHelpers` | Pure helper functions over per-window tiling state maps. |
| `TriggerParser` | Matches modifier and pointer-button activation from configuration. |
| `DebouncedScreenAction` | Debounce utility that merges rapid screen changes. |
| `GeometryHelpers` | Geometry rounding helpers that stay accurate under fractional scaling. |
| Pure decision headers | Stateless placement decisions (`CentringDecisions`, `DesktopArrivalParks`, `DesktopMoveStash`, `DragPolicyTransition`, `GestureEndDecisions`, `MinimizeFloatMarks`, `PixelSizeDecisions`, `PlacementStatement`, `PreTileDecisions`, `RunningWindowsDecisions`, `ScrollDecisions`, `StackDecisions`, `StripKeys`, `UntileDecisions`, `WindowContextEdge`, `WindowContextHold`, `WindowFlagEdges`, `WindowScreenDecisions`). |

## Use

```cpp
#include <PhosphorCompositor/DecorationManager.h>
#include <PhosphorCompositor/IHost.h>
#include <PhosphorCompositor/IPlacementTransport.h>
#include <PhosphorCompositor/PlacementDragTracker.h>
#include <PhosphorCompositor/PlacementSnapHandler.h>

class MyHost : public PhosphorCompositor::IHost { /* ... */ };

void wireHost(MyHost& host, PhosphorCompositor::IPlacementTransport& transport)
{
    PhosphorCompositor::DecorationManager decorations(host);
    PhosphorCompositor::PlacementDragTracker dragTracker(&host);
    PhosphorCompositor::PlacementSnapHandler snapHandler(&host, &transport);
}
```

## Architecture

```
Placement Runtime (daemon over D-Bus or embedded in-process)
    ↕ IPlacementTransport (DBusPlacementTransport or in-process adapter)
Shared Placement Handlers and Decision Helpers (this library)
    ↓ calls and observes
IHost (implemented by each compositor host)
```

The placement runtime decides *where* windows belong. The shared handlers coordinate drag tracking, snap assist,
screen changes, and decoration state. The compositor host implements `IHost` to observe native windows and apply
geometry.

## Dependencies

- `Qt6::Core`, `Qt6::Gui`, `Qt6::DBus`
- [`phosphor-protocol`](../phosphor-protocol/README.md), [`phosphor-identity`](../phosphor-identity/README.md)
