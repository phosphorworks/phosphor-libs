<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-ipc

phosphor-ipc is a typed JSON channel over a Unix socket for Phosphor applications such as phosphor-shell. With it,
compositor keybinds, external scripts and other shells start Phosphor actions by verb
(`examplectl call launcher.toggle`).

## Responsibility

Modern Wayland shells (DMS, Noctalia, Quickshell) ship a typed CLI built on a single socket. Their requests are JSON,
and a schema describes their targets. `phosphor-ipc` is the Phosphor equivalent. The control, query and event
interfaces of the suite use it. D-Bus is only for the interfaces of the system and of other programs.

The library owns these parts:

- **`IpcRouter`** is the central dispatcher. A `QLocalServer` listens on the socket of the app (see [Socket names](#socket-names)). The router
  registers QObject "targets" by name. It walks their `QMetaObject` to make JSON schemas. It dispatches calls through
  `QMetaMethod::invoke`, and answers when the method returns or later through a deferred reply. It routes
  signal-broadcast events to the subscribers of each target, and it sends events to one client connection.
- **`IpcTarget`** is a QML element. Plugin authors declare one for each verb namespace that they expose, and put
  `Q_INVOKABLE`-style functions directly on it. `IpcTarget.emitEvent("name", [args])` sends a JSON event to every
  subscriber on (target, name).
- **`IpcSchemaGenerator`** converts a `QMetaObject` to a JSON Schema. Every documented QMetaType maps to a JSON Schema
  fragment. An unknown type becomes `{"description": "custom QMetaType: <name>"}` without a `type` constraint.
- **`IpcClient`** is an asynchronous client of the wire format. A C++ program uses it to drive a running application.
  See [Client](#client).
- **`IpcEngine::install`** is a small bridge. It stores the application's `IpcRouter` on the `QQmlEngine`, so that
  `IpcTarget` instances find it in `componentComplete`.

- **`PhosphorIpcCli`** is the client for the command line, as a library of its own. It has the subcommands `call`,
  `list`, `schema`, `subscribe`, `batch`, `help` and `completion`. Each app has a small program of its own that names
  its socket, such as `examplectl` for an app named `example`. See [Command-line program](#command-line-program).

### CMake targets

| Target | Contents | Links |
| --- | --- | --- |
| `PhosphorIpc::PhosphorIpcCore` | The router, the client, the wire format, the schema generator, the call context and the descriptor channel | `Qt6::Core`, `Qt6::Network` |
| `PhosphorIpc::PhosphorIpc` | `IpcTarget` and `IpcEngine`. It passes the core on, so it stands for both | The core, `Qt6::Qml` |
| `PhosphorIpc::PhosphorIpcQml` | The QML module `Phosphor.Ipc`, which registers `IpcTarget` | `PhosphorIpc::PhosphorIpc` |
| `PhosphorIpc::PhosphorIpcCli` | The client for the command line | The core |
| `PhosphorIpc::phosphor-ipc-reference` | The build tool that makes the [reference pages](#reference-pages) of a program | `Qt6::Core` |

A program without a QML engine links the core. The header `PhosphorIpc/PhosphorIpc.h` includes all headers, so it
needs `PhosphorIpc::PhosphorIpc`.

`find_package(PhosphorIpc)` finds every target. With `COMPONENTS Core` or `COMPONENTS Cli`, it does not look for
`Qt6::Qml`. The component `Qml` stands for the two targets that need it.

### Socket names

Each app has its own socket, named after the app. An app name has lower-case ASCII letters, digits and `-`, and
starts with a letter.

| Function | Result for the app `example` |
|---|---|
| `IpcRouter::defaultSocketPath(app)` | `$XDG_RUNTIME_DIR/example.sock` |
| `IpcRouter::socketEnvironmentVariable(app)` | `EXAMPLE_SOCKET` |
| `IpcRouter::socketPathForApp(app)` | `$EXAMPLE_SOCKET` when it is set and not empty, else the default path |

The server and its clients use `socketPathForApp()`, so that they agree on the path. The variable lets a test session
or a nested session use a private socket. An app with more than one instance gives each instance its own path (for
example `example-<display>-<pid>.sock`).

An app with one instance on each Wayland display names its socket after the display:

| Function | Result for the app `phosphor` with `WAYLAND_DISPLAY=wayland-1` |
|---|---|
| `IpcRouter::displayName(display, runtime)` | `wayland-1` |
| `IpcRouter::displaySocketPath(app)` | `$XDG_RUNTIME_DIR/phosphor-wayland-1.sock` |
| `IpcRouter::displaySocketPathForApp(app)` | `$PHOSPHOR_SOCKET` when it is set and not empty, else the path above |

`displayName()` gives the display part of `<app>-<display>.sock`, with one rule for every app. A display in the
runtime directory loses that directory, and then a leading `/`. Each byte that is not an ASCII letter, a digit, `-`, `_` or `.` becomes `_`. An
empty display is `wayland-0`. `displaySocketPath()` gives nothing when `XDG_RUNTIME_DIR` is not an absolute path, or
when the path is longer than 107 bytes, the limit of a socket address on Linux.

The name `phosphor-appearance` belongs to the appearance of the desktop shell. A shell serves the read-only target
`appearance` on `socketPathForApp("phosphor-appearance")`, and each app that follows the colors of the desktop reads
it there.

The name `phosphor-placement` belongs to the program that places the windows. It serves
`displaySocketPathForApp("phosphor-placement")`.

`PhosphorTestIsolation.cmake` points `PHOSPHOR_APPEARANCE_SOCKET` and `PHOSPHOR_PLACEMENT_SOCKET` at paths with no
listener, so that no test reaches a program of the running session. An app gives the variables of its own sockets
with `SOCKET_VARIABLES`.

The name `phosphor` belongs to the Phosphor compositor. Its socket is `displaySocketPath("phosphor")`, and the
compositor exports the path as `PHOSPHOR_SOCKET` to its clients.

## Key types

| Type | Purpose |
|------|---------|
| `PhosphorIpc::IpcRouter` | The dispatcher of one application. It owns one `QLocalServer`, the registry of named targets, and the subscription set of each socket. It is single-threaded and runs on the thread that owns it, normally the GUI thread. |
| `PhosphorIpc::IpcTarget` | QML element. Each instance binds to one target name. The functions declared on the instance become callable. The explicit `emitEvent(name, args)` sends wire events. |
| `IpcProtocol.h` | The wire-format constants, the parser and the serializer, in the namespace `PhosphorIpc`. The router, `IpcClient` and `PhosphorIpcCli` share them. |
| `PhosphorIpc::IpcEngine` | Bridge between an `IpcRouter` that the application owns and the `IpcTarget` instances in QML. |
| `PhosphorIpcCli::run` | Runs the command-line client for a `PhosphorIpcCli::Program`: its name, its version and how it finds its socket. `programForApp()` makes the program of an app. |
| `PhosphorIpc::IpcSchemaGenerator` | Converts a `QMetaObject` to a JSON Schema. The schema response uses it, and the CLI uses it to validate arguments on the client side. |
| `IpcSchemaFile.h` | Writes the schemas of all targets to a file, and compares them with it. See [Reference pages](#reference-pages). |
| `PhosphorIpc::IpcCallContext` | Mixin for a C++ target. `sendErrorReply(code, message, detail)` fails the running wire call, as `QDBusContext` does for D-Bus. `isReduced()` tells whether the access check reduced it. `deferReply()` gives the answer to an `IpcPendingReply` for later. `connectionId()` names the client connection that made the call, and `connectionPid()` names the process that opened it. |
| `IpcAccess.h` | The function table (`IpcFunctionInfo`, `IpcLockClass`), the event table (`IpcEventInfo`) and the types of the access check (`IpcCallInfo`, `IpcAccess`). See [Functions and access](#functions-and-access). |
| `PhosphorIpc::SingleInstanceSocket` | Makes one process the only instance of a program, and gives it the arguments of each later start. See [One instance of a program](#one-instance-of-a-program). |
| `PhosphorIpc::IpcDescriptorServer`, `PhosphorIpc::IpcDescriptorClient` | Pass file descriptors beside the calls. See [File descriptors](#file-descriptors). |
| `PhosphorIpc::UniqueFd` | Owns one file descriptor, and closes it at its end. |
| `PhosphorIpc::IpcReconnectingClient` | An `IpcClient` that connects again after a restart of the server, and subscribes again. |
| `PhosphorIpc::IpcClient` | Asynchronous client over one `QLocalSocket`: calls, the target list, schemas and subscriptions. It never blocks the event loop. |
| `PhosphorIpc::IpcPendingReply` | Move-only handle to a deferred call. `finish(result)` or `fail(...)` answers it one time. If the handle is dropped without an answer, the call fails with `CALL_ABANDONED`. |

## Use

### C++ shell composition root

```cpp
#include <PhosphorIpc/IpcEngine.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QGuiApplication>
#include <QQmlApplicationEngine>

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    // Declare `router` BEFORE `engine`. The engine is then destroyed
    // first, and each IpcTarget unregisters from a router that is
    // still alive.
    PhosphorIpc::IpcRouter router;
    // $MYAPP_SOCKET, or $XDG_RUNTIME_DIR/myapp.sock
    if (!router.start(PhosphorIpc::IpcRouter::socketPathForApp(QStringLiteral("myapp")))) {
        qWarning("IPC router failed to start "
                 "(XDG_RUNTIME_DIR unset, another live listener on "
                 "the same path, or insufficient permissions)");
        // Application can continue without IPC; failure is non-fatal.
        // The router auto-recovers from STALE socket files (left
        // behind by a crashed previous run) — those don't cause
        // start() failures.
    }

    QQmlApplicationEngine engine;
    PhosphorIpc::IpcEngine::install(&engine, &router);
    engine.loadFromModule(...);  // shell QML
    return app.exec();
}
```

The shell QML can then declare `IpcTarget` instances anywhere in the component tree. Each one registers itself
through the router that is stored on the engine.

### QML side

```qml
import Phosphor.Ipc
import Phosphor.Theme  // for Theme singleton; omit if not needed

IpcTarget {
    target: "theme"

    signal modeChanged(string mode)  // schema-visible

    function setMode(mode: string) {
        Theme.mode = mode           // apply state mutation
        modeChanged(mode)           // notify in-QML observers
        emitEvent("modeChanged", [mode])  // broadcast on the WIRE
    }
}
```

The schema generator shows both `Q_INVOKABLE` methods and declared signals. Thus `myappctl schema theme` shows
the signals that a client can subscribe to.

**A call to the QML signal (for example `modeChanged(mode)`) does NOT broadcast to wire subscribers**. It only starts
the connections in QML. Only `emitEvent(name, args)` delivers on the wire. This split is by design. Introspection of
Qt signals through `qt_metacall` collides with the dispatch that moc generates. Also, the explicit `emitEvent` follows
the model that "wire-visible state transitions are an explicit contract". For delivery in QML AND on the wire, plugin
authors must call both.

### Failing a call

If a method cannot do what the client asked, it fails the call. The client then gets an error frame instead of a
reply:

```jsonc
{"type":"error","id":42,"code":"NO_PANE","message":"no pane 7","detail":{"pane":7}}
```

A C++ target inherits `IpcCallContext` next to `QObject`, and calls `sendErrorReply` while its method runs:

```cpp
class Control : public QObject, protected PhosphorIpc::IpcCallContext
{
    Q_OBJECT
public:
    Q_INVOKABLE int focus(int pane)
    {
        if (!exists(pane)) {
            sendErrorReply(QStringLiteral("NO_PANE"), QStringLiteral("no pane %1").arg(pane),
                           {{QStringLiteral("pane"), pane}});
            return 0; // dropped
        }
        ...
    }
};
```

The code lets a client tell the failure from others. [Error codes](#error-codes) lists the shared ones. A target uses
one of them where it fits, and its own code for another case. The detail is an object with facts about the failure.
It is optional. `sendErrorReply(message)` sends the code `CALL_FAILED`.

A QML function calls `sendError` or `sendErrorReply` on its `IpcTarget`:

```qml
IpcTarget {
    target: "theme"
    function setMode(mode: string) {
        if (mode !== "light" && mode !== "dark") {
            sendError("INVALID_ARG", "mode is light or dark", { argument: "mode" })
            return
        }
        Theme.mode = mode
    }
}
```

The router drops the return value of a failed call. Outside a wire call (a direct C++ call, a QML binding),
`calledFromIpc()` is false and `sendErrorReply` does nothing.

A nested event loop inside the method (`QEventLoop::exec`, `QDialog::exec`) can run other slots of the target. These
slots also see no call. There, `sendErrorReply` and `deferReply` do nothing and write a warning.
`QCoreApplication::processEvents` does not start a loop of its own, and the slots that it runs see the method's call.

In both cases, a method that waits for something defers its reply. It does not wait in a loop. A nested loop also
holds back the later requests of the method's own connection until the method returns. Thus a method must never wait
there for another request from the same client.

`IpcRouter::invoke` reports the failure as `InvokeOutcome::CallFailed` with the target's message. It reports
`InvokeOutcome::Denied` when the access check refuses the call or its answer.

### Answering later

A call that takes time (it runs a process, or waits for the user) does not have to block the router. The method
defers its reply and returns immediately. The target answers later through the `IpcPendingReply` that it keeps:

```cpp
class Packages : public QObject, protected PhosphorIpc::IpcCallContext
{
    Q_OBJECT
public:
    explicit Packages(PhosphorIpc::IpcRouter& router);

    Q_INVOKABLE void install(const QString& name)
    {
        Job& job = newJob();
        job.reply = deferReply();          // no reply goes out on return
        startJob(job, name);               // may end at once, and answer
    }

Q_SIGNALS:
    void output(const QString& line);      // listed by the schema

private:
    void onOutput(Job& job, const QString& line)
    {
        // To the caller only, ahead of the reply.
        m_router.sendEvent(job.reply.connectionId(), QStringLiteral("pkg"), QStringLiteral("output"), {line});
    }
    void onFinished(Job& job, int exitCode)
    {
        if (exitCode == 0) {
            // The pending reply tells whether the call is reduced now. The
            // answer of the context does not count here.
            job.reply.finish(describe(job, job.reply.isReduced()));
        } else {
            job.reply.fail(QStringLiteral("exit code %1").arg(exitCode));
        }
    }
    ...
};
```

Defer the reply before the work starts, so that work that ends immediately can answer. Keep one pending reply for
each call. A method that can answer immediately also asks its pending reply:
`reply.finish(describe(reply.isReduced()))`. With `isReduced()` of the context in this place, the client gets
`SESSION_LOCKED` while the session is locked (see [Functions and access](#functions-and-access)). If every call
assigns to a single member, the next call abandons the call that the member held. The router sends no reply when a
deferring method returns, and it drops the return value. Meanwhile, the router continues to answer other calls on the
same connection.

| Rule | Behavior |
| --- | --- |
| One answer | `finish(result)` sends the reply. `fail(message)` sends a `CALL_FAILED` error, and `fail(code, message, detail)` sends an error with the target's code and an optional detail. The first answer stands. Later answers do nothing and return false. If a method calls `sendErrorReply` after `deferReply`, the call gets that error when the method returns, unless the pending reply answered first. |
| Never left waiting | If an `IpcPendingReply` is destroyed (or overwritten by a move) without an answer, the call fails with `CALL_ABANDONED`. |
| Closed connection | If the connection of the call has closed, `finish` and `fail` drop the answer and return false, with no warning. The same occurs for a pending reply that outlives the router. True means that the router queued the answer on an open connection. A client that went away before the router noticed loses it, and `connectionClosed` follows. |
| Move-only, router thread | The handle moves and cannot be copied. Answer it and destroy it on the router's thread. Debug builds assert this. In release builds, `finish` and `fail` write a warning, return false and keep the call. The handle can then still answer it on the router's thread. |
| Handles that hold no call | `deferReply()` returns a handle whose `isValid()` is false in these cases: outside a wire call, a second time in one call (with a warning), on a direct `IpcRouter::invoke`, and when the connection already has `IpcRouter::MaxPendingCallsPerConnection` deferred calls waiting. On `invoke`, which has no client to answer later, `invoke` reports `InvokeOutcome::Deferred`. Past the cap, the call fails with `CALL_FAILED` when the method returns. |
| Call ids | A call sent without an id has id 0. `finish` answers it with `"id":0`. `fail` answers it with an error that has no id, as for all requests without an id. |

QML functions have no `deferReply`. A deferred call needs a C++ target.

### Functions and access

A target can give the router a table of its functions. An entry has the name of a function, its lock class and its
time limit:

```cpp
if (!router.registerTarget(QStringLiteral("windows"), &windows)) {
    return false; // another target has the name
}
router.setFunctionInfo(QStringLiteral("windows"), {
    {.name = QStringLiteral("list"), .lockClass = PhosphorIpc::IpcLockClass::Reduced},
    {.name = QStringLiteral("close"), .lockClass = PhosphorIpc::IpcLockClass::Refused},
}, &windows);
```

```qml
IpcTarget {
    target: "radio"
    functions: [
        { name: "status", lockClass: "reduced" },
        { name: "scan", lockClass: "refused", timeoutMs: 10000 }
    ]
    ...
}
```

| Lock class | While the session is locked |
| --- | --- |
| `Refused` | The call fails. |
| `Reduced` | The function works, but does less. A query leaves out its private fields. An action does only the part that is allowed, and fails with `SESSION_LOCKED` for the rest. |
| `Allowed` | The function works as before. |

`timeoutMs` is how long the answer can take. The router does not enforce it. The schema gives it to clients, and
`IpcRouter::functionInfo()` gives the table back. `PhosphorIpcCli` waits that long for the answer.

The same table describes the function for the people and programs that call it, and `setEventInfo()` describes the
events. The schema of the target carries both, so a client can check its arguments and show help:

```cpp
router.setFunctionInfo(QStringLiteral("outputs"), {
    {.name = QStringLiteral("setScale"),
     .lockClass = PhosphorIpc::IpcLockClass::Refused,
     .description = QStringLiteral("Sets the scale of an output."),
     .arguments = {{.name = QStringLiteral("output"), .description = QStringLiteral("The name of the output.")},
                   {.name = QStringLiteral("scale"),
                    .description = QStringLiteral("The scale."),
                    .minimum = 0.5,
                    .maximum = 4}},
     .errors = {{.code = QStringLiteral("NO_OUTPUT"), .description = QStringLiteral("The output is gone.")}},
     .effect = PhosphorIpc::IpcEffect::Temporary},
}, &outputs);
router.setEventInfo(QStringLiteral("outputs"), {
    {.name = QStringLiteral("changed"),
     .description = QStringLiteral("An output changed."),
     .query = QStringLiteral("list")},
}, &outputs);
```

The properties `functions` and `events` of a QML target take the same data. Their members have the names of the
schema:

| Where | Members | C++ |
| --- | --- | --- |
| A function | `description`, `lockClass`, `timeoutMs`, `params`, `returns`, `errors`, `effect` (`saved` or `temporary`) | `IpcFunctionInfo` |
| An event | `description`, `params`, `query` | `IpcEventInfo` |
| An entry of `params` | `name`, `description`, `type`, `default`, `enum`, `minimum`, `maximum`, `unit` | `IpcArgumentInfo` |
| `returns` | `description`, `type`, `fields` | `IpcResultInfo` |
| An entry of `fields` | `name`, `description`, `type`, `unit`, `private` | `IpcResultField` |
| An entry of `errors` | `code`, `description` | `IpcErrorInfo` |

The `query` of an event is the function of the same target that returns the state that the event tells about. It takes
no argument. A client can run it as the query of its subscribe (see [Subscribe with a query](#subscribe-with-a-query)).

`type` is for a parameter or a result whose declaration names no type of JSON. An example is an untyped parameter of a
QML function. The allowed values and the range of an argument of the type `array` are those of its entries. The schema
has them in `items`.

A client can send the `default` when its user gives no value, so it must equal the default of the method. The schema marks a parameter that a call can leave out with
`"optional": true`. This comes from a default argument in C++. A function with default arguments is one function in
the schema.

Every member but the name is optional. `IpcRouter::withoutDescription()` names each function, argument and event of
the registered targets that has no description. A test of the application compares it with an empty list. QML makes a
signal for each property, such as `textChanged`. The list leaves out such a signal if it has no parameter. Describe it
in the event table if the target sends it.

The router does not know the session. The application gives each of its routers one check, and the check decides about
each call:

```cpp
using namespace PhosphorIpc;

router.setAccessCheck([&session](const IpcCallInfo& call) -> IpcAccess {
    if (!session.isLocked() || call.lockClass == IpcLockClass::Allowed) {
        return {};
    }
    if (call.lockClass == IpcLockClass::Reduced) {
        return {.kind = IpcAccess::Kind::Reduce};
    }
    // Also a function without a class.
    return {.kind = IpcAccess::Kind::Deny,
            .code = QString::fromUtf8(ErrorCode::SessionLocked),
            .message = QStringLiteral("the session is locked")};
});
```

| Rule | Behavior |
| --- | --- |
| Order | The router asks the check after it finds the function, and before it reads the arguments. It asks for C++ and QML targets, and also for a direct `IpcRouter::invoke`, whose connection ID and process ID are 0. |
| Reduced call | `IpcCallContext::isReduced()` tells whether the check reduces the call now. The method asks one time, after its last wait, and builds its whole answer from that value. It also asks before it acts or sends an error. A QML function asks `isReduced()` of its `IpcTarget`. |
| Another object builds the answer | The method asks `isReduced()` itself and gives the value to that object. The object can also ask its own `IpcCallContext`, which tells about the calls that run now. But a true answer does not count for the method, and the client then gets `SESSION_LOCKED`. The router cannot tell the method from another function of the same object that asks. |
| Tables | `list` and `schema` need no check, so the tables hold only fixed texts and values, never private state. |
| Answer | The router asks the check again before a result or an error of the target goes out, also for a direct `IpcRouter::invoke`. A call that is refused by then gets the error of the check. When the call is reduced now, the answer goes out only if the target asked `isReduced()` and was last told true. If not, the caller gets `SESSION_LOCKED`. This is also so for an error that the target sends before it asks, because its text and detail can be private. The router forgets a true answer when, while the call is not reduced, `isReduced()` tells anyone so or a direct `IpcRouter::invoke` returns. Thus a full answer that was built during a short unlock does not go out after the next lock. An answer without a result has nothing to hide, and goes out unchecked. |
| Deferred reply | The target asks `IpcPendingReply::isReduced()` right before it builds its answer or acts. A true answer of `IpcCallContext` does not count for a deferred answer. This also works when nobody waits for the answer. |
| Function that locks the session | Give it the class `Allowed` when it returns a value. If not, the second check refuses its answer. |
| Function without a class | `IpcCallInfo::lockClass` is empty. `functionsWithoutClass()` names each such function, so a test of the application finds them. |
| No check | The router allows each call, and warns one time when a client calls a function that has a class. `hasAccessCheck()` tells a test whether there is a check. |
| What the check must not do | It must not wait, throw, run an event loop, call the router or delete a target. |
| Two tables for one name | A table that C++ gives without an object stays. The router ignores the table of a target for that name with a warning, so a QML target cannot loosen the classes of the application. |

The check does not cover events, `list` and `schema`. Thus the target keeps private content out of its events:

- Notification text, clipboard text, file paths and media metadata never go into an event.
- Another event can have private content only while the session is unlocked, such as the title in an event about a
  window. The target takes the lock state from the application. `isReduced()` does not help, because it is false
  outside a call.
- A deferred job that sends events to its caller asks `IpcPendingReply::isReduced()` before each `sendEvent`.
- After the unlock, a target that left something out sends its state again.

### Connections and events to the caller

The router gives an id to each client connection that it accepts. The id is unique in the process and is never used
again, also across routers. While a call runs, `IpcCallContext::connectionId()` returns the id of the connection
that made it. It returns 0 for a call that came from no connection (a direct `IpcRouter::invoke`), and outside a call.

`IpcCallContext::connectionPid()` returns the process ID of the client that made the call. The router reads it from
the kernel (`SO_PEERCRED`) one time, when it accepts the connection. Thus it names the process that connected, and a
client cannot claim a different process. It is 0 where `connectionId()` is 0, on a platform other than Linux, and when
the kernel gives no answer.

`IpcRouter::sendEvent(connectionId, target, signal, args)` writes one event to that connection, whether or not the
connection subscribed to something. Use it to send the output of a call to the client that made the call. The frame
names the event with `target` and `signal`, and has no `subscriptionId`.

Declare the event as a signal on the target, as for broadcast events, so that `myappctl schema` lists it. The
schema then also offers the signal for subscription. A subscriber gets only what `broadcastEvent` sends under that
name. Thus a target that wants both kinds of listener calls both.

The id belongs to the router that runs the call. A target registered on more than one router sends through the router
that accepted the connection.

`sendEvent` returns true when it queued the event on an open connection. It returns false, and writes nothing, in
these cases:

- The target name or the signal name is empty.
- The id names no open connection of the router.
- The call is not on the router's thread. Debug builds assert, and release builds write a warning. `broadcastEvent`
  drops its event in the same way.
- The connection is more than 16 MiB behind. The output limit of broadcasts applies: the router closes the connection
  with a warning.

A fifth argument, `qint64* lineBytes`, receives the size of the line that the event used, newline included. A target
that counts the bytes that its client has read uses it. It is 0 when `sendEvent` returns false.

`IpcRouter::connectionClosed(id)` comes one time after each connection closes, for these causes: the client went away,
the router closed it, or `stop()` ran. The router sends it from the event loop, never synchronously from inside a call
into the router such as `sendEvent` or `stop`. Thus a slot can stop the work of that connection and destroy its
pending replies immediately. A target method that runs a nested event loop can get the signal inside that loop, as it
can get any queued signal.

The router's destructor sends `connectionClosed` for the connections that it closes. By then, a receiver that holds
the router as a member is partly destroyed. Thus the receiver declares the router after the state that its slot
uses, or disconnects first.

A client that gets an event that it did not subscribe to can ignore it. `myappctl call` prints the events sent to
its call on stderr.

`IpcRouter::connectionOpened(id)` comes when the router accepts a connection, before it reads from it.
`connectionCount()` returns the number of connections that are open now. `setMaxConnections(max)` sets a limit on
them, for a socket that other processes can reach, such as a socket forwarded to another host. If `max` connections
are open, the router closes a new connection immediately and does not read it. That connection gets no id,
`connectionOpened` and `connectionClosed` do not come for it, and `connectionRefused()` comes. A lower limit closes no
open connection. The default, 0, sets no limit.

`IpcRouter::hasSubscribers(target, signal)` tells whether a connection subscribes to the pair now. Thus it tells
whether `broadcastEvent` has a connection to write to. If a target's events cost work to make (it merges them, or runs
a timer for them), the target asks first, and skips the work while there are no subscribers. A subscription counts
from the subscribe that the router accepted. It stops at its unsubscribe, the close of its connection, the end of the
target's subscriptions, or `stop()`. The router keeps a count for each pair, so the call is one hash lookup.

`IpcRouter::subscribersChanged(target, signal)` comes when that answer changes: the first subscriber to the pair
came, or the last one went. The router sends it from the event loop, as it does `connectionClosed`. It sends it only
when the answer is different from the answer of the previous signal for the pair. Thus a subscriber that comes and
goes before the event loop runs causes no signal. The router's destructor sends none.

`stop()` closes each connection immediately and drops the data that it did not write yet. Answers written just before
the call never arrive. `stop(IpcRouter::StopMode::Flush)` delivers them first. The router stops listening and forgets
its connections immediately, as `stop()` does. The call writes what each client can take at once, so it also works after
the event loop of the program ended. The rest needs the event loop, and the connection closes when all is written. A
client that does not read within the timeout (`DefaultFlushTimeoutMs`, 5 seconds, or the second argument) loses the
rest. The delivery does not need the router, so you can destroy the router immediately after the call.

### Command-line program

An app gets its command-line client with one call. Link `PhosphorIpc::PhosphorIpcCli`:

```cpp
#include <PhosphorIpcCli/PhosphorIpcCli.h>

int main(int argc, char** argv)
{
    return PhosphorIpcCli::run(PhosphorIpcCli::programForApp(QStringLiteral("myappctl"), QStringLiteral("myapp"),
                                                             QStringLiteral("1.0.0"),
                                                             QStringLiteral("Controls a running MyApp.")),
                               argc, argv);
}
```

The program finds the socket as the router does, with `IpcRouter::socketPathForApp()`: `$MYAPP_SOCKET`, else
`$XDG_RUNTIME_DIR/myapp.sock`. `--socket PATH`, before or after the subcommand, overrides it. An app whose socket
follows another rule fills a `Program` with its own `defaultSocket`.

A program that parses its own command line, such as `example ctl`, runs one generic subcommand with
`PhosphorIpcCli::runCommand(programName, command, args, socketPath)` in its own `QCoreApplication`.
`isCommand()` tells whether a word is one of them. The messages then start with `programName`. The last parameter of
`runCommand()`, and `Program::disabledCommands`, name the subcommands that the program does not take.

```
myappctl theme setMode dark
myappctl theme setMode --arg mode=dark
myappctl call theme.setMode dark
myappctl audio changeVolume -5
myappctl pkg install foo --timeout 0    # waits for a deferred answer
myappctl list
myappctl list --all                     # each function with its arguments
myappctl help theme.setMode             # or: myappctl theme setMode --help
myappctl schema theme | jq
myappctl theme status --field mode      # prints one member of the result
myappctl subscribe theme.modeChanged    # stays connected, streams events
myappctl subscribe 'theme.*' audio.volumeChanged --initial --reconnect
myappctl batch < calls.txt
```

The program reads the schema of the target before it calls the function:

| Topic | Rule |
| --- | --- |
| Values | A `VALUE` is the next argument of the function. `--arg NAME=VALUE` names the argument. An unknown, missing or doubled argument is a usage error. |
| Missing arguments | The last arguments stay away if they are `optional`, and the server uses its own defaults. Another argument gets its `default` in the schema. Thus both defaults must be equal. |
| Overloads | The first one that takes the arguments. The router selects by the number of arguments alone, so a later overload with the same number is a usage error. |
| Large numbers | An argument of the type `integer` outside the range of `qint64` is a usage error. Where the schema has no type, a value of only digits outside that range is one too. From 2^53 on, an `integer` argument takes only digits, not `1e16`. An argument of the type `number` takes the nearest double. So does a larger number inside a JSON array or object. |
| Types | The schema gives the type, so the name `3` stays text. Where the schema has no type, a value that is JSON goes as JSON. `--string NAME=VALUE` always sends text. |
| Words with `-` | A number is never an option. After `--`, no word is an option. |
| Dotted names | The names of targets and functions can have dots. `call` and `help` take the longest target that has the function. `subscribe` splits at the last dot. |
| Names of subcommands | A subcommand wins over a target with the same name. |
| Text of the server | Control characters come out as an escape, so that they cannot change the terminal. |

| Exit code | Meaning |
|---|---|
| 0 | Success, also when a function returns `false` |
| 1 | An error from the server such as `NO_SUCH_TARGET`, or another failure, such as a full disk for the output. Also a connection that ended after the call went out, because the call can have run |
| 2 | A usage error |
| 3 | No socket or no connection. No call went out, so a script can safely use a fallback |
| 4 | No answer in time, to the call or to the request for the schema before it. So the call can still run. Also a `subscribe` that got too few events in its time |

A program that has its own exit codes can use these, so that it runs the subcommands with no change to its codes.

The program waits as long as the `timeoutMs` of the function, else two seconds. `--timeout SECONDS` changes that time,
and also covers the request for the schema. `--timeout 0` waits without a limit, for a deferred call that answers when
its work ends. Events that the target sends to the call go to stderr when they arrive, one compact JSON line each. Thus
stdout has only the result.

These options are for every subcommand:

| Option | Effect |
| --- | --- |
| `--compact` | JSON on one line. Without it, a JSON result has indents. |
| `--field PATH` | Prints a part of the result. `items.0.name` is the member `name` of the first entry of `items`. A path with no value is an error with exit code 1. The path cannot name a member that has a dot in its name. `list`, `help` and `completion` do not take it. |
| `--quiet` | Prints only errors. The exit code tells the rest. |

#### Help and completion

These subcommands print what the schema of the running server says. They call no function.

| Command | Output |
| --- | --- |
| `list --all` | One line for each function, such as `theme.setMode <mode> [save]`. A call can leave out an argument in brackets. |
| `help TARGET`, `TARGET --help` | The functions and events of the target, with their descriptions. |
| `help TARGET.NAME` | The description, arguments, result and errors of a function, or the arguments of an event. |
| `call TARGET.FUNCTION --help`, `TARGET FUNCTION --help` | The same for the function. The function does not run. |
| `help` | The usage text. It needs no server. |
| `completion bash`, `completion zsh`, `completion fish` | The script that completes the program in the shell. It needs no server. |

The descriptions, the allowed values and the ranges come from the function table (see
[Functions and access](#functions-and-access)). Without a table, the help shows only names and types.

The script asks the program for the words at each Tab. It completes the subcommands, targets, functions, events,
options, argument names and allowed values of the running server. Without a server, only the subcommands and the
options are left. The program has at most one second for its answer.

A package installs the output of `completion` for each shell. This build step needs no server:

```cmake
foreach(shell bash zsh fish)
    add_custom_command(OUTPUT myappctl.${shell}
        COMMAND myappctl completion ${shell} > myappctl.${shell}
        DEPENDS myappctl VERBATIM)
endforeach()
add_custom_target(myappctl_completions ALL DEPENDS myappctl.bash myappctl.zsh myappctl.fish)
```

| Shell | Install as |
| --- | --- |
| bash | `share/bash-completion/completions/myappctl` |
| zsh | `share/zsh/site-functions/_myappctl` |
| fish 4 or later | `share/fish/vendor_completions.d/myappctl.fish` |

Debian and Ubuntu packages use `share/zsh/vendor-completions/_myappctl` for zsh.

To try a script, run `source <(myappctl completion bash)`, the same with `zsh`, or
`myappctl completion fish | source`. In zsh, run `autoload -U compinit; compinit` first, if your configuration does not.

A host such as `example ctl` has no script of its own, because a shell completes a program and not a word after it. The
completion of the host can ask for the candidates:

```
example ctl completion --candidates zsh -- call theme.
```

The words after `--` are those after `example ctl`, without their quotes. The last one is the word at the cursor, which
can be empty. The answer to a host leaves out `completion` and `--version`. Each line of the answer has three parts with
tabs between them:

| Part | Content |
| --- | --- |
| Kind | `word` for a whole word, `part` for a word that goes on, or `files` when the shell completes a file name |
| Value | The word. For `files`, the start of the word before the file name, such as `--socket=` |
| Description | One line, or nothing |

A host that has these names itself puts `help` and `completion` in the disabled subcommands. `--help` after a
target, a function or a subcommand goes away with `help`.

#### Reference pages

`phosphor-ipc-reference` is a build tool. It makes the Markdown page of a program for `docs/` and its man page. Both
have the usage, each function and event, the exit codes and the environment. The tool reads two files of the app's
repository, so a build needs no running program and no display:

| File | Content | Who writes it |
| --- | --- | --- |
| `myappctl.schemas.json` | The schemas of all targets | A test of the app, with `IpcSchemaFile` |
| `myappctl.program.json` | The name, the summary and the other text of the program | You |

The tables of an app belong to its live targets, and the types of the arguments come from their C++ or QML
declarations. The client program has neither. A tool that links them would link the whole app. A test of the app
already registers every target without a display, so the test writes the schemas:

```cpp
#include <PhosphorIpc/IpcSchemaFile.h>

void TestIpc::schemaFile()
{
    QList<QJsonObject> schemas;
    const QStringList targets = router.listTargets();
    for (const QString& target : targets) {
        schemas.append(router.schemaFor(target));
    }
    const QString path = QStringLiteral(MYAPP_SOURCE_DIR "/docs/myappctl.schemas.json");
    if (qEnvironmentVariableIsSet("MYAPP_WRITE_SCHEMAS")) {
        QVERIFY(PhosphorIpc::IpcSchemaFile::write(path, schemas));
    }
    const auto same = PhosphorIpc::IpcSchemaFile::check(path, schemas);
    QVERIFY2(same, qPrintable(same.error_or(QString())));
}
```

The program file has these members. An unknown member is an error:

```json
{
    "name": "myappctl",
    "title": "myappctl reference",
    "summary": "control a running MyApp",
    "introduction": "This page lists the commands of `myappctl` and the functions of MyApp. It is for the writers of scripts.",
    "project": "MyApp",
    "copyright": "2026 MyApp Team",
    "license": "GPL-3.0-or-later",
    "description": ["`myappctl` talks to the socket of a running MyApp."],
    "environment": [{"name": "MYAPP_SOCKET", "description": "The path of the socket."}],
    "exitCodes": [{"code": 5, "description": "MyApp is too old."}],
    "disabledCommands": ["batch"],
    "sections": [
        {"title": "Examples", "content": [{"text": "Set the mode:"}, {"code": ["myappctl theme setMode dark"]}]}
    ],
    "seeAlso": [{"man": "myapp(1)"}, {"title": "Sessions", "link": "session.md"}]
}
```

| Member | Rule |
| --- | --- |
| `name`, `title`, `summary`, `introduction`, `project`, `copyright`, `license` | Required. `title` and `introduction` are for the Markdown page, `summary` and `project` for the man page. |
| `exitCodes` | They add to the exit codes of the client, or replace the text of one. |
| `disabledCommands` | The same as `Program::disabledCommands`. Without `subscribe`, the events are not on the page. |
| `sections` | They come after the environment, in this order. Each entry of `content` is a `text` or the lines of a `code`. |
| `seeAlso` | `man` is for the man page. `title` with `link` is for the Markdown page. |

A text of the two files is plain text, and the tool escapes it. A part between two backticks becomes code. The page has
no date, version or path, so each build gives the same page. The commands, the options and the exit codes of the client
come from phosphor-ipc. Write the page again after you move to another version of the library.

```cmake
include(GNUInstallDirs)
set(program ${CMAKE_CURRENT_SOURCE_DIR}/myappctl.program.json)
set(schemas ${PROJECT_SOURCE_DIR}/docs/myappctl.schemas.json)
set(page ${PROJECT_SOURCE_DIR}/docs/myappctl.md)

# The man page, in each build.
add_custom_command(OUTPUT myappctl.1
    COMMAND PhosphorIpc::phosphor-ipc-reference man ${program} ${schemas} --output myappctl.1
    DEPENDS PhosphorIpc::phosphor-ipc-reference ${program} ${schemas} VERBATIM)
add_custom_target(myappctl_man ALL DEPENDS myappctl.1)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/myappctl.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)

# The page in the repository: `cmake --build build --target myappctl_page` writes it.
add_custom_target(myappctl_page
    COMMAND PhosphorIpc::phosphor-ipc-reference markdown ${program} ${schemas} --output ${page} VERBATIM)
# The test fails when the page is not that of the two files. It needs a name that no target has, because the check of
# the test isolation takes a test with the name of a target for a program.
if(BUILD_TESTING)
    add_test(NAME test_myappctl_page
        COMMAND PhosphorIpc::phosphor-ipc-reference markdown ${program} ${schemas} --check ${page})
    include(${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorTestIsolation.cmake)
    phosphor_apply_command_test_isolation(test_myappctl_page)
endif()
```

After a change of a function, build the test, write the schemas with it, and then write the page. The
first command builds only the test, because the man page needs the schemas and a new app does not have them yet:

```
cmake --build build --target test_ipc
MYAPP_WRITE_SCHEMAS=1 ctest --test-dir build -R test_ipc
cmake --build build --target myappctl_page
```

Two tests keep the page right. The test of the app fails when the schemas are not those of the program. The test
`test_myappctl_page` fails when the page is old. The tool runs in the build, so a cross build needs an emulator
(`CMAKE_CROSSCOMPILING_EMULATOR`), as for the completion scripts. The tool exits with 1 for a page that differs and for
a wrong file, and with 2 for a wrong command line.

#### Events

`subscribe` takes one or more events, or `TARGET.*` for each event in the schema of a target. Put `TARGET.*` in quotes,
because the shell can take the `*`. Each event is one line of JSON:

```jsonc
{"args":["dark"],"event":"modeChanged","target":"theme"}
// With --initial
{"event":"modeChanged","initial":{"mode":"light"},"target":"theme"}
```

| Option | Effect |
| --- | --- |
| `--count N` | Ends after N events, with exit code 0. A line with `initial` does not count. With `Ctrl+C` or `SIGTERM` before that, the exit code is 1. Without `--count`, that is the normal end, with exit code 0. |
| `--timeout SECONDS` | Ends after that time. The exit code is 0, or 4 when `--count` did not get its events or the subscriptions did not start. |
| `--initial` | Prints the state first. It is the result of the `query` that the event table names. Each later change is an event. An event without a `query` is an error. With `TARGET.*`, one event with a `query` is enough. The queries run one after the other, and the events without a query start first. |
| `--reconnect` | Waits for the server, and subscribes again after each end. Each problem goes to stderr one time. Events can be missing in between, so `--initial` prints the state again. When one event fails, the others keep their subscription. |

With `--field`, the path starts at the object of the line, such as `args.0`. An event that does not have the path prints
nothing. Without `--reconnect`, the program exits with 1 when the server ends the connection or a subscription.

#### Many calls

`batch` reads one call from each line of its input, as `TARGET FUNCTION [VALUE...]` or `call TARGET.FUNCTION [VALUE...]`,
with the options of a call. It makes them on one connection:

```
# Quotes work as in a shell, but there are no variables.
theme setMode dark
theme setName "My theme"
theme setColors '{"accent": "#ff0000"}' --quiet
```

- Each call runs when its line comes, so a program can keep `batch` open in a pipe.
- An empty line and a line that starts with `#` do nothing.
- It stops at the first error, with the exit code of that error. The calls before it stay done. `--keep-going` runs the
  other lines too, and the exit code is that of the first error.
- The exit code is 3 only when no call went out. If a call went out, a missing connection gives 1.

### Acceptance harness

`phosphor-shell-libs/examples/phosphor-ipc-demo/` is the canonical end-to-end test. The demo window has a live event
log panel that shows the broadcast stream. Run `call count.increment` with any program of `PhosphorIpcCli`, such as
`examplectl`, from one other terminal, and the events show in the demo window in real time. You do not need a
separate `subscribe` terminal:

```
# terminal 1
./bin/phosphor-ipc-demo --socket /tmp/p.sock
# terminal 2
examplectl --socket /tmp/p.sock call count.increment        # demo's event log gains an entry
examplectl --socket /tmp/p.sock subscribe count.countChanged   # optional: same events on stdout
```

## Wire protocol

Each message is one JSON object on one line, UTF-8, terminated by `\n`. This shape is newline-delimited JSON
(NDJSON). The protocol is stable across protocol version 1.

The version is a build-time invariant only. A `static_assert` in `IpcProtocol.h` checks the
`PHOSPHOR_IPC_PROTOCOL_VERSION` compile definition. The version is NOT sent on the wire, and there is no handshake to
agree on a version. An incompatible change shows as malformed-request errors with an older peer.

### Requests from the client to the server

```jsonc
// Call
{"type":"call","id":42,"target":"greet","fn":"sayHello","args":["nate"]}
// Enumerate targets
{"type":"list","id":43}
// Schema for one target
{"type":"schema","id":44,"target":"greet"}
// Subscribe to a signal. Server streams events tagged with this id
// until unsubscribe / disconnect
{"type":"subscribe","id":45,"target":"count","signal":"countChanged"}
// The same with a query. The reply has the result of the query
{"type":"subscribe","id":47,"target":"count","signal":"countChanged","query":{"fn":"status","args":[]}}
// Cancel a subscription
{"type":"unsubscribe","id":46,"subscriptionId":45}
```

### Responses from the server to the client

```jsonc
{"type":"reply","id":42,"result":"Hello, nate"}
// Event to a subscription
{"type":"event","subscriptionId":45,"args":[7]}
// Event to one connection (IpcRouter::sendEvent), with no subscription
{"type":"event","target":"pkg","signal":"output","args":["fetching"]}
{"type":"error","id":42,"code":"NO_SUCH_TARGET","message":"..."}
```

An error can also have a `detail` object. The member is absent when the object is empty.

### Error codes

The router sends these codes: `NO_SUCH_TARGET`, `NO_SUCH_FN`, `NO_SUCH_SIGNAL`, `NO_SUCH_SUBSCRIPTION`,
`INVALID_ARG`, `INVOCATION_FAILED`, `MALFORMED_REQUEST`, `CALL_FAILED`, `CALL_ABANDONED`.

| Code | Meaning |
| --- | --- |
| `INVALID_ARG` | A value is wrong. The detail has `argument`, the name of the argument. For a part of an argument it also has `index` or `path`. When the number of arguments is wrong, there is no detail. |
| `INVOCATION_FAILED` | The router could not run the method. Or the method ran, and its result has too many levels (see [Limits](#limits)). |
| `CALL_FAILED` | The method ran and failed the call without a code (see [Failing a call](#failing-a-call)). |
| `CALL_ABANDONED` | The target deferred the reply and then dropped the call without an answer (see [Answering later](#answering-later)). |

A target sends these codes, and `INVALID_ARG`. An access check sends `SESSION_LOCKED` and `ACCESS_DENIED`. The
router sends `SESSION_LOCKED` in place of an answer that a target did not reduce. It sends `CANCELED` to a subscribe
that an unsubscribe ends (see [Subscribe with a query](#subscribe-with-a-query)). The codes are constants in
`ErrorCode` (`IpcProtocol.h`). A target can define its own code for a case that this table does not have, and its
documentation lists the code.

| Code | Meaning |
| --- | --- |
| `NO_WINDOW`, `NO_OUTPUT`, `NO_SCREEN`, `NO_WORKSPACE`, `NO_LAYOUT`, `NO_APP`, and `NO_X` for another object | The object does not exist. |
| `SESSION_LOCKED` | The session is locked. |
| `ACCESS_DENIED` | This caller cannot use the function. |
| `DIALOG_OPEN` | An open dialog blocks the surface. |
| `BUSY` | Another client holds it. |
| `NOT_CONFIRMED` | `confirm=true` is missing. |
| `UNAVAILABLE` | The service is not there. |
| `NOT_SUPPORTED` | The object exists, but cannot do this. |
| `CANCELED` | The user, an app or the client itself stopped the action. |
| `WRITE_FAILED` | The file was not written. |

### Request ids and order

Each reply, and each error that belongs to a request, has the request's `id`. The client matches them by this id.
The router answers most calls in request order. But it answers a deferred call when the target finishes it, and that
can be after the replies to later calls on the same connection.

A client that keeps more than one request in flight gives each request its own id. That id must also be different from
the id of each live subscription on the connection, because the error that ends a subscription has the subscription
id. All data that the router writes to one connection arrives in the order that the router wrote it.

An id is an integer from -2^53 to 2^53. Each JSON reader has the same value for an integer in that range. The router
refuses another id with `MALFORMED_REQUEST`. When the router refuses a request whose id it could read, the error has
that id. The error for a line that it could not read has no id.

A subscribe needs no id. A subscription without one has the id 0, which no unsubscribe can name. It ends with its
connection.

### Subscribe with a query

A client that reads a state and then subscribes can miss a change between the two. With a `query`, the router runs the
function of the same target and adds the subscription in one step. Each change is in the result of the query, or comes
as an event after the reply. The access check applies to the query. When the query fails, the client gets its error,
and there is no subscription. A query can defer its reply. The subscription then starts with the answer, so the target
reads its state when it answers. For the same reason, a query runs no event loop after it reads its state.
An unsubscribe before the answer ends the subscribe with the error `CANCELED`. An older router does not know
`query`: it subscribes and answers with `null`.

### Calls without a reply

A call with `"noReply": true` gets no reply and no error. The router checks it and runs it as each other call, also when
the method defers its reply. An absent `id` alone still gets a reply. A line that the router cannot read as a request
gets its `MALFORMED_REQUEST` also with this member. `IpcClient::notify()` sends such a call.

### Bytes

JSON has no type for bytes, and `variantToJson()` reads a `QByteArray` as UTF-8 text. A method that returns bytes
returns `bytesToJson(bytes)`, which is a base64 string. `bytesFromJson(value)` gives the bytes back, and gives nothing
for a value that is not base64 with its padding.

### Limits

| Limit | Value | Past the limit |
| --- | --- | --- |
| Length of one request line | 1 MiB (1,048,576 bytes), or `IpcRouter::setMaxRequestLineBytes()` | The router closes the connection. |
| Consecutive lines that are not requests | 16 | The router closes the connection at line 17. |
| Values in `args` | 4096 | `MALFORMED_REQUEST` |
| Arguments of one method | 10 | `INVALID_ARG` |
| Levels of lists and objects in a result | 512 (`MaxVariantNesting`) | `INVOCATION_FAILED`. A list that contains itself has no end, so it passes the limit too. |
| A number argument | The range of the parameter's type | `INVALID_ARG` |
| Subscriptions on one connection | 256 | `MALFORMED_REQUEST` |
| Subscriptions to one signal of a target on one connection | 1 | `MALFORMED_REQUEST` |
| Deferred calls that wait on one connection | 256 | `CALL_FAILED` when the method returns |
| Event bytes that a connection has not read | 16 MiB | The router closes the connection. |

## Client

`IpcClient` is a client of the wire format for a C++ program that drives a running application. An example is
[phosphor-mcp-ipc](../phosphor-mcp-ipc/README.md), which offers the calls of an application to an agent. The client
never blocks the event loop. Each request returns immediately, and its callback runs when the answer comes.

```cpp
#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QDebug>

PhosphorIpc::IpcClient client;
QObject::connect(&client, &PhosphorIpc::IpcClient::closed, [](const QString& reason) {
    qWarning() << "IPC connection ended:" << reason;
});
client.connectToServer(PhosphorIpc::IpcRouter::socketPathForApp(QStringLiteral("myapp")));
client.call(QStringLiteral("theme"), QStringLiteral("setMode"), {QStringLiteral("dark")},
            [](const PhosphorIpc::IpcReply& reply) {
                if (reply.isError()) {
                    qWarning() << reply.errorCode << reply.errorMessage;
                    return;
                }
                qDebug() << reply.result;
            });
```

The comment of the class in `IpcClient.h` is the full contract. The parts below are what a program meets first.

### Requests

`call`, `notify`, `list`, `schema`, `subscribe` and `unsubscribe` each make one request.

| Subject | Rule |
| --- | --- |
| Ids | Each request gets its own id, and the function returns it. `notify` returns nothing. A request from another thread gets no id and returns 0. Ids only grow, also from one connection to the next. Thus a request never takes the id of a live subscription. The id of `subscribe` is the id of the subscription. |
| Order | Any number of requests can be in flight. The answers can come in any order, because a deferred call answers after later calls. |
| Callbacks | Each callback runs one time, from the event loop. It never runs inside the function that made the request. A callback can be empty. |
| A request while the client connects | The request waits, and the client sends it when the connection is made. It fails with `CONNECTION_CLOSED` when the connection is not made. |
| A request that the server would refuse | The client does not send it. It fails with `INVALID_REQUEST` or `REQUEST_TOO_LARGE`. |
| Time | `call` takes a time limit as its last argument. Without an answer in that time, the call fails with `TIMEOUT`, and the client drops a late answer. The call can still run. Without a limit, a deferred call can take as long as its work, and `close()` ends each wait. |
| A call without an answer | `notify(target, function, args)` has no callback. Nothing tells the caller whether the call ran. |
| A callback that runs an event loop | While that loop runs, the client handles no further line of the server. A loop that waits for another answer of the same client never ends. The time limit of a call does not wait, and its `TIMEOUT` comes inside that loop. The end of the connection does not wait. Its failures and `closed()` come inside that loop. |

`IpcReply` holds the result, or an error with its code, message and detail. The code is the server's (`ErrorCode`, or
the code that a target gave) or one of the client's. The client's codes never travel on the wire. A
target can choose any code, also one that reads like a code of the client. `IpcReply::fromClient` tells the two
apart.

| Code of the client | When |
| --- | --- |
| `NOT_CONNECTED` | The client had no connection and was not making one. |
| `CONNECTION_CLOSED` | The connection ended before the answer came. The request can have reached the server and run. |
| `TIMEOUT` | The answer did not come in the time limit of the call. The call can have run, or can still run. |
| `WRITE_QUEUE_FULL` | The request does not fit in the queue of bytes that the client has not written yet. |
| `REQUEST_TOO_LARGE` | The request line is longer than the most that the server reads: 1 MiB, or `setMaxRequestLineBytes()`. |
| `INVALID_REQUEST` | The request has an empty target, method or signal name, more than 4096 arguments, or arguments nested deeper than a JSON line holds. Or it is an `unsubscribe` with the id 0 or an id outside -2^53 to 2^53. Also a request from another thread. |
| `MALFORMED_REPLY` | The server sent an error that has no code. |

### Connection

- `connectToServer(path)` takes an absolute path. `IpcRouter::socketPathForApp()` gives the path of an app's
  router (see [Socket names](#socket-names)). A name without a leading `/` is a file in the temporary directory, as `QLocalSocket` takes it.
- `connectToServer` returns `false` while a connection is open or in progress.
- On Linux, a server that runs as another user is a failed connection. The client sends it nothing.
- `connected()` and `closed(reason)` come from the event loop. A connection that fails immediately (no socket at the
  path) leaves the client unconnected when `connectToServer` returns.
- `serverPid()` is the process ID of the server, from the kernel.
- A connection that is not made within the connect timeout ends as a failed connection.
- A line of the server that is not a JSON object ends the connection. So does a line with an id that is not an
  integer. The client drops the lines that came after such a line. The client ignores an object of a type that it
  does not know.
- When the connection ends, each request that still waits fails with `CONNECTION_CLOSED`. An answer that the client
  received before the end, and before a line that it cannot read, still reaches its callback. Then `closed(reason)`
  comes, one time for each connection.
- The subscriptions end with the connection, without `subscriptionEnded`.
- `connectToServer` can start a new connection when `state()` is `Unconnected`.

### Events

- The events of a subscription come as `eventReceived(subscriptionId, target, signal, args)`. They start after the
  answer to `subscribe`.
- No event of a subscription comes after `unsubscribe`. That holds also for an event that the server had already
  sent. It holds also for an event that waits in the event loop after the end of a connection.
- An error that the server sends under the id of a subscription ends the subscription with `subscriptionEnded`. An
  example is `NO_SUCH_TARGET` when the target goes away.
- Events that a target sends to the connection (`IpcRouter::sendEvent`) come with the subscription id 0.

### A server that restarts

`IpcReconnectingClient` keeps its connection and its subscriptions over a restart of the server:

```cpp
PhosphorIpc::IpcReconnectingClient client(PhosphorIpc::IpcRouter::socketPathForApp(QStringLiteral("myapp")));
client.subscribe(QStringLiteral("theme"), QStringLiteral("modeChanged"));
QObject::connect(&client, &PhosphorIpc::IpcReconnectingClient::ready, [] {
    // Read the state again.
});
client.start();
```

- `ready()` comes when all subscriptions are active, after each interruption: a new connection, or the end of one
  subscription by the server. It also comes after a new `subscribe()`. Events can be missing before it.
- `disconnected(reason)` comes one time after each `ready()`, when the connection is lost. It also comes one time after
  `start()`, when the connection fails before the first `ready()`.
- The client watches the directory of the socket, and connects when the socket appears. A timer from 250 ms to 5 s is
  the backup.
- When the server answers no subscribe for 5 seconds, the client closes the connection and tries again. A client without
  a subscription asks nothing, so only the time limit of its calls tells of such a server.
- Never destroy the client in a slot of its signals. Use `deleteLater()`.
- A subscription that the server refuses holds back `ready()`. The client writes one warning and asks again.
- A call without a connection fails at once with `NOT_CONNECTED`. The client never keeps it for the next connection.
  The time limit of a call is 5 seconds by default.

`IpcClient::subscribeWithQuery()` subscribes and reads the state in one step
(see [Subscribe with a query](#subscribe-with-a-query)).

### Limits of the client

| Setting | Default | Past the limit |
| --- | --- | --- |
| `setMaxPendingWriteBytes` | 16 MiB | The request fails with `WRITE_QUEUE_FULL`. A server that stops reading cannot grow the client's memory. The least value is 1 byte. |
| `setMaxRequestLineBytes` | 1 MiB | The request fails with `REQUEST_TOO_LARGE`. Give the router the same limit. |
| `setMaxReplyLineBytes` | 64 MiB | The client ends the connection. A server that never ends a line cannot grow the client's memory. The value is from 1 byte to the largest `qint64` less 1. |
| `setConnectTimeout` | 5000 ms | The connection attempt fails. A value of 0 or less waits without a limit. |

### Lifetime

- The client is single-threaded, as the router is. Each function runs in the thread of the client.
- The destruction of the client drops the callbacks that wait, and does not run them. They can hold objects that are
  gone by then.
- Never destroy the client inside one of its callbacks or signals. `deleteLater()` is safe there, except inside an
  event loop that such a callback runs.

## One instance of a program

`SingleInstanceSocket` makes one process the instance of a program, before the event loop runs:

```cpp
using PhosphorIpc::SingleInstanceSocket;

QCoreApplication app(argc, argv);
SingleInstanceSocket instance(PhosphorIpc::IpcRouter::displaySocketPath(QStringLiteral("myapp-instance")));
SingleInstanceSocket::Result result = instance.acquire();
if (result == SingleInstanceSocket::Result::Secondary) {
    if (instance.activate(app.arguments(), qEnvironmentVariable("XDG_ACTIVATION_TOKEN"))) {
        return 0;
    }
    // The other process can be at its end. Take its place then.
    result = instance.acquire(5000);
}
if (result != SingleInstanceSocket::Result::Primary) {
    return 1;
}
QObject::connect(&instance, &SingleInstanceSocket::activated, &window, [&](const QStringList& arguments) {
    // No access check runs before this.
    if (!session.isLocked()) {
        window.open(arguments);
    }
});
```

- The instance holds a lock (`flock`) on `<socket>.lock`. Two programs that start together never both get it, also when
  a crash left the socket.
- The process holds the lock until it exits. Thus a successor starts after the last save. Never remove the file.
- `acquire(waitMs)` waits for the end of the running instance, for a program that replaces it.
- A program makes one object for a path and keeps it. A second one in the same process gets `Secondary`, because the
  process holds the lock already.
- `activate()` returns `false` when the instance does not confirm the start in 2 seconds. An instance whose event loop
  does not run can still get the start later.
- The access check of a router does not cover `activated`. A slot that must not act while the session is locked checks
  the lock itself.
- On Linux, `activate()` gives nothing to a server that runs as another user, and returns `false`.
- Connect to `activated` before anything runs an event loop. A start without a receiver is lost.
- Give this socket a name of its own, and start the program's `IpcRouter` after `acquire()` gave `Primary`. Two routers
  that start at the same time on one stale socket can take the path from each other, and the lock prevents that.

## File descriptors

A line of JSON cannot carry a file descriptor, such as a DMA-BUF or a memory file with pixels.
`IpcDescriptorServer` and `IpcDescriptorClient` pass them over a second socket, whose path the application gives. The
client sends its descriptors and gets a token of 128 random bits. It puts the token into a normal call:

```cpp
// The client
PhosphorIpc::IpcDescriptorClient descriptors(descriptorSocketPath);
const int descriptor = memory.get();
const QString token = descriptors.send({&descriptor, 1});
if (!token.isEmpty()) {
    ipc.call(QStringLiteral("overlay"), QStringLiteral("setImage"), {token, width, height}, onReply);
}

// The target, with the same socket path in m_descriptors.listen()
void Overlay::setImage(const QString& token, int width, int height)
{
    const std::vector<PhosphorIpc::UniqueFd> images = m_descriptors.take(token, connectionPid());
    if (images.size() != 1) {
        sendErrorReply(QStringLiteral("NO_IMAGE"), QStringLiteral("the descriptor did not come"));
        return;
    }
    // Check the type and the size of the descriptor before its use.
}
```

- `take()` reads the socket itself. So it does not matter which of the two sockets the event loop reads first.
- `take()` gives the descriptors one time, and only for a call from the process that sent them.
- A message has 1 to 4 descriptors, and 16 clients of one process can have a connection. The limit counts for each
  process, and there is none over all processes. It stops an accident, not a hostile program of the same user.
- About 64 messages of a client can wait. When the socket is full of messages that no call took, `send()` fails until
  their time ends. The server closes a connection with 128 messages, which only another client can reach.
- Make the calls in the order of `send()`, and call `take()` before the function returns. `take()` closes the older
  messages of the same `IpcDescriptorClient`, because their calls are over. Such a call failed before its `take()`,
  for example with `SESSION_LOCKED`. A wrong token closes nothing.
- Call `send()` directly before the call, and take several tokens of one call in the order of `send()`. A
  `QVariantMap` or a JSON object sorts by its keys, so pass the tokens in a list.
- The messages wait in the socket, also after the end of the client. The server closes a message that no call takes in
  2 to 4 seconds, and writes a warning.
- `send()` returns an empty token when there is no server or when its socket is full. It writes each problem to the log
  one time until the next success. The server writes a problem at most one time in 10 seconds.
- No function waits for the other program. But the close of a descriptor that nobody took can take time for some types,
  such as a TCP socket with `SO_LINGER`.
- Both ends refuse a program of another user. The channel needs Linux, because only Linux gives the process of a
  connection.
- Each program that can call the router can also send descriptors. The other program can change or shrink a memory file
  later, unless the file has the seals against it (`F_SEAL_SHRINK`, `F_SEAL_WRITE`).

## Arbitration and lifecycle

- **Duplicate target ids.** If the SAME `QObject` registers again under the SAME name, the call succeeds silently and
  changes nothing (no warning, no signal emitted again). If a DIFFERENT `QObject` registers under an existing name,
  the router rejects it with a `qWarning` and keeps the first registration. `registerTarget` returns `bool`. Thus
  wrappers such as `IpcTarget` can detect the rejection and skip the paired unregister at teardown.
- **Signal names validated at subscribe.** If the target's metaobject does not declare the signal, the subscribe
  fails with `NO_SUCH_SIGNAL`. A typo shows immediately, and later `emitEvent` calls are not silently ignored.
- **Subscriptions belong to one socket.** A subscription id is unique in its connection, not globally. The wire
  identity is (socket, `subscriptionId`). If a live subscription on the connection uses an id, a subscribe with that
  id fails with `MALFORMED_REQUEST`.
- **A target's subscriptions end with it.** `unregisterTarget` ends them. The destruction of a target object that was
  never unregistered also ends them. Each subscriber gets `NO_SUCH_TARGET` under its subscription id. A later target
  with the same name does not send events to it.
- **Not destroyed from its own stack.** Never destroy the router from inside a call that it runs or a signal that it
  emits (a target method, a `connectionClosed` slot). `stop()` is safe there. `deleteLater()` is also safe, except
  inside a nested event loop that a target method runs. That loop runs the deletion while the method's call is still
  on the stack.
- **Disconnect removes subscriptions.** When a subscriber socket disconnects, the router drops all its subscriptions
  and the deferred calls of the connection. `connectionClosed(id)` follows.
- **Socket path.** `start()` has no default path. An app gives its own, usually `IpcRouter::socketPathForApp()`, and
  an empty path makes `start()` fail. Give `start(socketPath)` an absolute path. A name without a leading `/` is a file
  in the temporary directory, as `QLocalServer` takes it.
- **Stale socket files.** On `start`, if a file is at the socket path, the router tries a quick connect. If the
  connect is refused, the router unlinks the stale path and takes it. The router does not change a live listener
  (busy or not) or a file that is not a socket. In that case, `start` fails cleanly.
- **Socket mode without the umask.** The socket file has mode 0600. The router binds it in a new 0700 directory next
  to the path, sets the mode there and links it into place. Thus it never changes the umask, which all threads of the
  process share. `stop()` removes the socket file, unless a different file has taken the path since.
- **Peers of the same user only.** On Linux, the router reads the credentials of each peer (`SO_PEERCRED`) when it
  accepts the connection. A peer that runs as another user is closed at once, with a warning, and
  `connectionRefused()` follows. The socket mode already keeps other users out. This check is a second defense, for a
  socket in a directory that others can reach.
- **No idle timeout.** The router does not close a connection that sends nothing. A subscriber and a long-lived
  client send nothing for a long time, and a timeout would close them. Only the same user can connect, and
  `setMaxConnections()` limits the descriptors that idle peers can hold.
- **No automatic broadcast from Qt signals.** Plugin authors call `IpcTarget.emitEvent("name", args)` explicitly. A
  QML signal (for example `modeChanged(...)`) only tells subscribers in QML, NOT wire subscribers. This split is by
  design. Introspection of all Qt signals through `qt_metacall` collides with the code that moc generates for
  Q_OBJECT. Also, the explicit `emitEvent` follows the model that "wire-visible state transitions are an explicit
  contract".

## Dependencies

- `QtCore` (always)
- `QtNetwork` (for `QLocalServer` / `QLocalSocket`)
- `QtQml`, only for `PhosphorIpc::PhosphorIpc` and the QML module (for the QML registration of `IpcTarget`, and for
  the JavaScript values that the serializer turns into JSON)

The library does not use QtGui, and the static QML module `PhosphorIpcQml` does not need it.

## See also

- [phosphor-mcp-ipc](../phosphor-mcp-ipc/README.md): an MCP server that offers the calls of a socket to an agent,
  built on `IpcClient`.
- `phosphor-shell-libs/examples/phosphor-ipc-demo/`: the acceptance harness. Three `IpcTarget` instances
  (greet / count / set-value) use all of the wire interface: call, list, schema and subscribe.
