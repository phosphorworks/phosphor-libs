<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-protocol

phosphor-protocol is the contract of the placement service. It holds the wire types and the names of the interfaces.

## Responsibility

A daemon, a compositor-side plugin (such as a KWin effect) and a settings UI talk to each other over a
transport. This library is the one place that owns the shared `org.phosphor_works.Placement` wire surface. Thus
consumers do not each add their own magic strings and ad-hoc marshallers. The transport itself is not in this library.

The library has layers. The value vocabulary does not bring QtDBus into pure-compute consumers. The generic D-Bus
plumbing stays available for other uses.

```
phosphor-dbus              HasDBusStreaming
   ▲
phosphor-protocol          org.phosphor_works.Placement contract  ── this library
   ▲
PhosphorProtocol::Types    QtCore-only value vocabulary
```

## Key types

The wire surface has one header pair for each interface group. Thus a translation unit compiles again only when
the interface that it uses changes. Each group has a QtCore-only `*Types.h` and a matching QtDBus
`*Marshalling.h`:

| Interface group | Types header | Marshalling header |
|-----------------|--------------|--------------------|
| Drag        | `DragTypes.h`       | `DragMarshalling.h` |
| Window state | `WindowTypes.h`    | `WindowMarshalling.h` |
| Autotile    | `AutotileTypes.h`   | `AutotileMarshalling.h` |
| Snap navigation | `NavigationTypes.h` | `NavigationMarshalling.h` |
| Zone / overlay | `ZoneTypes.h`    | `ZoneMarshalling.h` |
| Compositor bridge | `BridgeTypes.h` | `BridgeMarshalling.h` |

The headers that all groups use:

| Header | Purpose |
|--------|---------|
| `PhosphorProtocol/ServiceConstants.h` | Canonical service name, object path, interface names (`org.phosphor_works.Placement.Tiling`, `.Screen`, `.Overlay`, …), API version, timeouts. **QtCore only**, shipped by `::Types`. |
| `PhosphorProtocol/Registration.h`     | `registerWireTypes()` does one-shot metatype registration. Call it once at startup. |
| `PhosphorProtocol/PhosphorProtocol.h` | Umbrella convenience header that pulls in everything. Prefer the per-interface headers. |

A `*Types.h` header is pure value vocabulary (`Q_DECLARE_METATYPE`, no QtDBus). The matching `*Marshalling.h` adds
the `QDBusArgument` operators and the `HasDBusStreaming` `static_assert` guard.

## Use

Register the wire types one time at startup. Then a variant can carry them to the transport:

```cpp
#include <PhosphorProtocol/Registration.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/ZoneTypes.h>

#include <QVariant>

using namespace PhosphorProtocol;

registerWireTypes();

const QVariant value = QVariant::fromValue(SnapAssistCandidate{});
const QString interface(Service::Interface::Overlay);
```

## Targets

| CMake target | Links | Linked by |
|--------------|-------|-----------|
| `PhosphorProtocol::Types`            | `Qt6::Core` only | Pure-compute domain libraries (snap engine, placement) that need to *name* protocol results but never touch the bus. |
| `PhosphorProtocol::PhosphorProtocol` | `::Types` + `Qt6::DBus` + `PhosphorDBus` | Placement transports, the daemon/effect entry points, transport round-trip tests. |

## Design notes

- **Value types do not depend on a transport.** A `*Types.h` header defines its structs with no QtDBus dependency.
  Thus a domain library can name `MoveTargetResult` and not link the bus. The `QDBusArgument` marshallers are free
  functions in the matching `*Marshalling.h`, on top of the types. The struct does not know how it travels.
- **One source of truth for interface names.** New compositor integrations use `ServiceConstants`. They do not
  write the string again.
- **Wire compatibility is explicit.** Some enums serialize as their legacy strings (for example the drag policy).
  Thus rolling upgrades do not need an ApiVersion bump. An unknown wire value parses to a safe default. It does not
  cause a failure.
- **Build-time marshaller check.** If you add a struct to a `*Types.h` and do not add its `operator<<` / `>>` in the
  matching `*Marshalling.h`, the `HasDBusStreaming` `static_assert` stops the build. Thus the error does not crash
  the D-Bus dispatch at runtime.

## Dependencies

- `QtCore`, `QtDBus`
- [`phosphor-dbus`](../phosphor-dbus/README.md): the `HasDBusStreaming` trait.

## See also

- [`phosphor-screens`](../phosphor-screens/README.md): `ScreenResolver` uses the `.Screen` service constants as its
  default endpoint.
- [`phosphor-snap-engine`](https://github.com/phosphorworks/phosphor-engine-libs/blob/main/libs/phosphor-snap-engine/README.md):
  the navigation result types (`MoveTargetResult`, `FocusTargetResult`, etc.) come from `NavigationTypes.h`. The
  snap engine links them without QtDBus through `PhosphorProtocol::Types`.
