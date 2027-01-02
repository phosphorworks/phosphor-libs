<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# Changelog

This file records each release of phosphor-libs, the shared Qt and C++ libraries of the suite.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). The versions follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html), as the phosphor-works conventions say.

## [Unreleased]

### Added

- phosphor-config: `HostDescriptor::programNames` gives the names of other programs that belong to a host, from the
  object `ProgramNames` of its descriptor. A settings page can then show the name of the layout editor of the host. The
  new field changes the size of the struct. Programs that use the library need a rebuild.
  ([workspace#476](https://github.com/phosphorworks/workspace/issues/476))
- phosphor-shortcuts: `IBackend::takenKey()` gives the key of a shortcut that another program gets. KGlobalAccel reports
  no such conflict by itself. ([workspace#469](https://github.com/phosphorworks/workspace/issues/469))
- `phosphor-rendering`: `DrawViewport::fromTopLeftRect()` gives the viewport and the scissor of a rect in an output.
- phosphor-control: `ModuleHost::setModulesPage()` names the page of the host that lists its modules, and the text of the
  button that opens it. The card of a section whose module did not load has this button when that module has no page of
  its own. The entries of a slot and its models have the text as `modulePageAction`.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- phosphor-wayland: `LayerSurface::letCompositorChooseScreen()` requests no output, so that the compositor puts the
  surface on the output that it prefers, which usually is the active one.
  ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- phosphor-wayland: `ClipboardDevice::read()` reads the clipboard with an id and a size limit. `readFinished()` gives
  the id back, so a caller can tell two contents of the same type apart. `cancelRead()` ends a read of a program that
  never finishes. `ownsSelection()` tells if the clipboard still has the selection of the device, and
  `clearSelection()` takes only that one away.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: add `DragOfferReader`. It reads what another program drags over a window, before the drop and in a
  thread. It works only with the exact version of Qt that the library was built with, and `isSupported()` tells that.
  `endsWithLineEnd()` tells if a list was cut in its last line.
  `answerOnlyCopy()` tells the compositor that the window can only copy, so that a source does not hear "move" while
  the user holds Shift.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-control: add shell APIs for design-language settings hosts. `ModuleHost` adds `setPlaceholderPageSource()`
  and `placeholderPageUrl()` for custom placeholder pages, `moduleSummaries` and `moduleSummariesChanged()`, a
  `Q_INVOKABLE` `retryModule()` overload, `shortcutTable` (`ShortcutTableModel`), and `configFiles`
  (`ConfigFileEntry`). `SidebarRows` adds a `controller` property and `navModel()` to build nested `NavList` trees with
  subject headings and dirty or badge counts. `ModuleContext` and `ModulePrepareContext` add
  `registerShortcutTableProvider()`, `registerConfigFile()`, and `updateConfigFileError()`. `ApplicationController` adds
  `registerConfigFile()`, `updateConfigFileError()`, `removeConfigFiles()`, `removeConfigFilesForOwner()`,
  `configFiles()`, and `configFilesData()`. ([workspace#55](https://github.com/phosphorworks/workspace/issues/55))
- phosphor-surfaces: add shared `QRhi` device-loss recovery to `SurfaceManager`. It detects device loss from window
  scene-graph signals and `notifyGraphicsDeviceLost()`. It emits `sharedGraphicsDeviceAboutToReset()` before
  teardown, recreates the shared `QRhi` with bounded exponential backoff, and reattaches surviving windows. It then
  emits `sharedGraphicsDeviceRecreated()` or `sharedGraphicsDeviceRecoveryFailed()`. Add `SharedGraphicsDeviceState`,
  `sharedGraphicsDeviceState()`, `sharedGraphicsDeviceGeneration()`, `setSharedRhiFactory()`, and backoff settings on
  `SurfaceManagerConfig`. ([workspace#306](https://github.com/phosphorworks/workspace/issues/306))
- phosphor-config: a host descriptor can declare an optional `Capabilities` array of capability tokens
  (`HostDescriptor::capabilities` and `HostDescriptor::hasCapability()`), and `host-descriptor.schema.json` validates
  it. ([workspace#195](https://github.com/phosphorworks/workspace/issues/195))
- phosphor-control: add `TabExtensionModel` and `TabExtensionSlot` so pages can host ordered module-contributed tabs
  alone or merged with built-in tabs. `SettingsFlickable` activates inactive tabs during deep-link reveals. Module
  extension metadata accepts an optional `Icon` (`ModuleExtensionMetadata::icon`), and `ExtensionSlotModel` exposes
  `IconRole`, `OrderRole` and `indexOfExtension()`.
  ([workspace#195](https://github.com/phosphorworks/workspace/issues/195))
- phosphor-control: add the controls `SettingsTextField`, `SettingsPathField`, `SettingsTimeField`, `SettingsCheckList`
  and `SettingsListEditor` to the settings page kit, and `FontFamilies`, the installed fonts for a `WideComboBox`.
  ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- phosphor-control: add `SettingsReorderList`, `SettingsShortcutField` and `AccessibleExpansion` to the settings page
  kit. They come from the settings pages of phosphor-engine-libs. `SettingsShortcutField` also works without an object
  that knows the other shortcuts. ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- phosphor-control: add the signal `ApplicationController::currentPageRequested()`. It tells that the user opened the
  page that is already current, for example with a search result.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- phosphor-control: add `ModuleContext::moduleIds()`. A page can leave out a setting that another module shows.
  ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- phosphor-paths: add `appConfigDirFor()`, the writable config directory of another app. A settings module that runs in
  another program finds the files of its app with it.
  ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- build: `phosphor_write_abi_manifest()` and `phosphor_install_abi_manifest()` take `REPOSITORIES`, the names of the
  repositories that the manifest keeps. A plugin that brings a library which its host does not have leaves it out.
  ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- phosphor-config: a host descriptor can declare an optional `ConfigVersion`, the positive integer format version of its
  configuration file (`HostDescriptor::configVersion`).
  ([workspace#26](https://github.com/phosphorworks/workspace/issues/26))
- phosphor-paths: `moveTreeContents()` returns whether each file moved. Its new parameter `last` names a file that moves
  after all others, so its existence tells that the move is complete. The new parameter `others` names the other trees
  of the same move, so a link into one of them follows it.
- phosphor-config: `JsonBackend::setConversionCheck()` lets a program say that the conversion of older settings into
  the file is still due. `setRequiresCurrentVersion()` does the same for a file of an old schema version. While the
  conversion is due, the backend refuses to write, so a save does not hide or change the settings of the user.
  `waitsForConversion()` tells this state from a faulty file.
  The check also speaks for a file without a version. When the conversion is not due, a save stamps the version, so a
  file that a user made by hand is not migrated as version 1 at the next start.
- phosphor-rules: `RuleStore::setSaveCondition()` lets a program stop the saves of the rules, for example while the
  conversion that makes the file is still due. The rules stay in memory until then.
- phosphor-config: `JsonBackend::setLockTimeout()` sets how long a write waits while another program holds the lock of
  the file, and `lockTimedOut()` tells that this was the reason of a failure. The default stays 5 seconds.
  phosphor-fsloader: add `FileLock::timedOut()`.
  ([workspace#203](https://github.com/phosphorworks/workspace/issues/203))
- phosphor-fsloader: `FileLock::setDefaultTimeout()` sets how long each lock of the process waits when its caller gives
  no time. The default stays 5 seconds. A program that must not stand still sets a short time at its start.
  `FileLock::ScopedTimeout` sets another time for one part of the code. `MigrationRunner` uses this time too, and
  `JsonBackend` uses it until a program calls `setLockTimeout()`.
- phosphor-rules: `RuleStore::setRetryInterval()` tries a save again when another program held the lock of the file. The
  rules wait in memory until then, also through a load. `savePending()` tries it at once. It is off by default.
- phosphor-rules: `RuleStore::lockTimedOut()` tells that the last write failed because another program held the lock of
  the file, as `JsonBackend::lockTimedOut()` does.
- phosphor-rules: `RuleStore::mistakesIn()` gives the mistakes of a document, or the reason why the store refuses it. It
  changes nothing. `RuleStore::takeWrittenDocument()` gives what the last save wrote, so that a host can tell its own
  save from one of the user. `RuleMistake::source` has the wrong entry.
  ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- phosphor-rules: `RuleStore::mistakes()` gives the reason for each wrong rule in its file, with the name of the rule and
  whether the version from before counts. `RuleSet::mistakes()` gives the reasons for a document.
  `Rule::parse()`, `MatchExpression::parse()` and `RuleAction::parse()` give the reason of one failure, and
  `ActionRegistry::undeclaredParam()` finds a param that an action does not declare.
  ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- phosphor-fsloader: `SettingsFallback::LeftOut` ends the message about a wrong entry of a list with "Leaving it out.".
  ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- phosphor-fsloader: add `SettingsFileWatcher`, `readSettingsFile()`, `parseSettings()` and `settingsFileMessage()`. A
  program can follow a JSON settings file that a user edits by hand, and can tell the line and the reason of a mistake.
  The words are the same in each program. The watcher reports a mistake only after the file did not change for 1 second,
  so a save in two steps gives none. ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- phosphor-fsloader: `WatchedFileSet` works in each thread that has an event loop, and its documentation now says so. In
  a worker thread, its warning about a watch that failed goes to the application thread.
- phosphor-fsloader: `WatchedFileSet` also reports a change of the owner or the permissions of a file, and has
  `checkNow()`. ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- phosphor-control: add `ApplicationController::notifyFilesWritten()` and the signal `filesWritten()`. A module announces
  with them that it wrote its files outside a save. A host can then tell its program to read them.
- phosphor-config: add `JsonBackend::loadedFileHash()`, the SHA-256 of the bytes that the last load read. A program that
  wrote the file can then know that another one read it.
  ([workspace#200](https://github.com/phosphorworks/workspace/issues/200))
- phosphor-rules: add `RuleStore::commitAllRules()`. It writes the file first, and keeps the old rules in memory when
  the write fails.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-ipc: `PhosphorIpcCli` takes `TARGET FUNCTION VALUE...` as a short form of `call`, values without names, and
  `--string NAME=VALUE`. `runCommand()` and `Program::disabledCommands` can switch a subcommand off.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: `PhosphorIpcCli` has the subcommands `help` and `completion`, and `list --all`. `help TARGET.FUNCTION`
  and `--help` after a function print its description, arguments, result and errors from the schema. `completion`
  prints a script for bash, zsh or fish, which completes targets, functions, argument names and allowed values from
  the running server. `call` also finds a function with a dot in its name.
  ([workspace#208](https://github.com/phosphorworks/workspace/issues/208))
- phosphor-ipc: add the build tool `phosphor-ipc-reference`, which makes the reference page and the man page of a program
  of `PhosphorIpcCli`. It reads the schemas from a file that a test of the app writes with the new `IpcSchemaFile`. A
  build thus needs no running program. The usage text lists the exit codes one per line.
  ([workspace#208](https://github.com/phosphorworks/workspace/issues/208))
- phosphor-ipc: `PhosphorIpcCli` takes `--compact`, `--field PATH` and `--quiet` for the output. `subscribe` takes
  several events and `TARGET.*`, and the options `--count`, `--timeout`, `--initial` and `--reconnect`. The new
  subcommand `batch` reads one call from each line of its input. `IpcEventInfo::query` (`query` in QML and in the
  schema) names the function that returns the state of an event, which `--initial` prints.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: add `PhosphorIpc::PhosphorIpcCore`, which holds the router, the client, the wire format and the call
  context without `Qt6::Qml`. `PhosphorIpc::PhosphorIpc` keeps `IpcTarget` and `IpcEngine`, and passes the core on, so
  its users keep their link lines. A program that returns a `QJSValue` from a C++ target, and uses no symbol of
  `PhosphorIpc`, registers the conversion itself. `PhosphorIpcCli` and phosphor-mcp-ipc link only the core.
  `find_package(PhosphorIpc)` takes the components `Core`, `Cli` and `Qml`. Add `registerVariantConverter()`, which
  gives `variantToJson()` the conversion of a type of another library.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: a target fails a call with a code, a message and a detail object:
  `IpcCallContext::sendErrorReply(code, message, detail)`, `IpcPendingReply::fail(code, message, detail)` and
  `IpcTarget.sendError(code, message, detail)` in QML. `ErrorCode` has the codes that all targets share, and an
  `INVALID_ARG` error of the router names the argument in its detail.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: add a function table and an access check (`IpcAccess.h`). `IpcRouter::setFunctionInfo()` and
  `IpcTarget.functions` give each function a lock class and a time limit. `functionInfo()` reads the table, and
  `functionsWithoutClass()` names the functions without a class. `IpcRouter::setAccessCheck()` takes the check of the
  application, which allows, reduces or refuses each call. The router asks it before it reads the arguments, and again
  before the answer goes out. `isReduced()` of the call context, the pending reply and `IpcTarget` tells a target that
  its call is reduced. A reduced call whose target does not ask gets `SESSION_LOCKED`.
  `IpcRouter::invoke()` gives the JavaScript value of a QML function back as a native value, such as a `QVariantMap`.
  `IpcRouter::InvokeOutcome` has the new value `Denied`.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: add `IpcDescriptorServer` and `IpcDescriptorClient`, which pass file descriptors beside the calls. The
  client gets a random token for its descriptors, and only a call from the same process can take them with it.
  `UniqueFd` owns one descriptor.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: add `SingleInstanceSocket`, which makes one process the only instance of a program with a lock that the
  process holds until it exits. A later start gives the instance its arguments and its activation token.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: add `IpcReconnectingClient`, a client that connects again after a restart of the server and keeps its
  subscriptions. A subscribe can hold a `query`, which the router runs in one step with it, so the client misses no
  change (`IpcClient::subscribeWithQuery()`).
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: `IpcClient::call()` takes a time limit and then fails with the client error `TIMEOUT`.
  `IpcClient::notify()` makes a call without a reply (`"noReply": true` on the wire). `IpcClient::serverPid()` is the
  process ID of the server. `setMaxRequestLineBytes()` of `IpcRouter` and `IpcClient` changes the limit of 1 MiB for a
  request. `bytesToJson()` and `bytesFromJson()` carry bytes as base64.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: the function table describes each function: its arguments with their default, allowed values, range and
  unit, the fields of its result, its errors, and whether a setter saves. `IpcRouter::setEventInfo()` and
  `IpcTarget.events` describe the events. The schema carries both tables, and `IpcRouter::withoutDescription()` names
  what they do not describe.
  ([workspace#208](https://github.com/phosphorworks/workspace/issues/208))
- phosphor-ipc: add `IpcRouter::displaySocketPathForApp()`, which reads the variable of the socket
  (`$PHOSPHOR_PLACEMENT_SOCKET` for `phosphor-placement`) before it uses the path of the display.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-config: a host descriptor has a `SocketRole`, the app name of its phosphor-ipc socket
  (`HostDescriptor::socketRole`).
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- `cmake/PhosphorTestIsolation.cmake`: add the parameter `SOCKET_VARIABLES` to `phosphor_apply_test_isolation()`,
  `phosphor_apply_command_test_isolation()`, `phosphor_apply_directory_test_isolation()`,
  `phosphor_gtest_discover_tests()` and `phosphor_check_test_isolation()`. An app names the variables of its own
  sockets with it, and each test gets a path where nothing listens.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-fsloader: add `FileLock` (`FileLock.h`), an RAII POSIX advisory lock on a `<path>.lock` sidecar file with
  mode `0600`, bounded retry timeout, and inode-checked cleanup.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-rules: add `RuleStore::loadFailed()` and `RuleStore::blankFile()` to report unreadable or truncated rule
  files.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-config: add `MigrationRunner::hasPendingSteps()` to test whether a document needs migration without running
  step callbacks.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-paths: add `appDataSubdirFor()` and `appStateDirFor()` (`SuiteDirectories.h`) for cross-app suite data and
  state directory lookups. Both validate the directory name and return an empty string for invalid input.
  ([workspace#60](https://github.com/phosphorworks/workspace/issues/60))
- phosphor-fsloader: add the embedded release-notes JSON schema (`:/phosphor/schemas/whatsnew.schema.json`),
  `loadReleaseNotes()`, `releaseNotesToVariantList()`, and `ReleaseNotesStore` (`ReleaseNotes.h`). The store validates
  release files, clamps entries to the app version, and tracks seen and notified versions in a shared state file.
  ([workspace#60](https://github.com/phosphorworks/workspace/issues/60))
- phosphor-control: add `--version` to `phosphor-control-metadata` and `VERSION` to
  `phosphor_add_control_module_metadata()`. Add `ModuleReleaseNotes` (`ModuleReleaseNotes.h`, registered in
  `org.phosphor.control`) to aggregate release notes across modules without loading plugins.
  Add `ModuleHost::modulesChanged()` to announce catalog updates after `start()` and live reload.
  ([workspace#60](https://github.com/phosphorworks/workspace/issues/60))
- phosphor-audio: add `PipeWireSpectrumProvider` (`PipeWireSpectrumProvider.h`), `SpectrumAnalyzer`
  (`SpectrumAnalyzer.h`), and lock-free SPSC `AudioRingBuffer` (`AudioRingBuffer.h`). They compute PipeWire audio
  spectra in-process with zero real-time callback allocations and zero steady-state frame allocations.
  ([workspace#191](https://github.com/phosphorworks/workspace/issues/191))
- phosphor-animation: add `AnimationUniformExtension::kExtensionBytes`, the extension size as a compile-time constant
  for hosts that size their UBO at compile time.
- phosphor-wayland: upgrade `ext_idle_notifier_v1` client binding from v1 to v2 with v1 fallback. `IdleNotifier` adds
  `inputOnly` (`setInputOnly()`, `isInputOnly()`, `inputOnlyChanged()`), `boundVersion()`, `isInputOnlySupported()`,
  `protocolVersion()`, and an explicit `wl_display*` constructor for v2 `get_input_idle_notification` support.
  ([workspace#170](https://github.com/phosphorworks/workspace/issues/170))
- phosphor-wayland: add `ExtForeignToplevelList` and `ExtForeignToplevelHandle` (`ExtForeignToplevelList.h`) wrapping
  `ext-foreign-toplevel-list-v1` with atomic `done` commits, identifier lookup, and raw handle access.
- phosphor-wayland: add `ExtImageCaptureSourceManager` and `ExtImageCaptureSource` (`ExtImageCaptureSource.h`)
  wrapping `ext-image-capture-source-v1` for output and foreign toplevel capture sources.
- phosphor-wayland: add `ExtImageCopyCaptureManager`, `ExtImageCopyCaptureSession`, and `ExtImageCopyCaptureFrame`
  (`ExtImageCopyCapture.h`) wrapping `ext-image-copy-capture-v1` with SHM and DMA-BUF constraint negotiation, frame
  metadata, and buffer renegotiation.
- phosphor-wayland: add `ShmBuffer` (`ShmBuffer.h`), a move-only `wl_shm` buffer backed by sealed `memfd` with format
  selection and `QImage` readback.
- phosphor-animation, phosphor-pointer and phosphor-surface: the uniform blocks tell a pack what its target holds: if it
  is the linear light of an HDR output, the matrix from sRGB to the primaries of that output, and its brightest white
  relative to SDR white. With a default block, a host sets only the peak (`kIOutputPeak`, `kUOutputInfo`). A host that
  sets nothing gets the colors of an SDR output.
  ([workspace#328](https://github.com/phosphorworks/workspace/issues/328), [workspace#332](https://github.com/phosphorworks/workspace/issues/332))
- phosphor-rendering: add `ShaderPass::setOutputColor()`, which gives a surface pack these values.
- phosphor-animation: add `iCoverCount` and `iCoverRects` to the contract (`kICoverCount`, `kICoverRects`, `kMaxCovers`),
  and `AnimationUniformExtension::setICovers()`. They give an animation pack the windows that covered its window when the
  transition started, so that the pack can handle the covered parts itself. The default is no covers, and the pack then
  plays on the whole window.
  ([workspace#318](https://github.com/phosphorworks/workspace/issues/318))
- phosphor-surface: add `usesHighlights` to the metadata of a pack and to `SurfaceShaderEffect`. A pack sets it when it
  draws light above SDR white of its own. A host can then give the pack a target that holds it.
- `cmake/PhosphorTestIsolation.cmake`: add `phosphor_add_test_data_dirs()` and the `DATA_DIRS` option of
  `phosphor_gtest_discover_tests()`, which give a test the folders of the data that it reads.
- `cmake/PhosphorTestIsolation.cmake`: add the `NO_LAUNCHER` option of `phosphor_check_test_isolation()`, for a
  project whose tests start the buses that they need.
- phosphor-shaders: a parameter of type `int` can have `options`, the names of its values, so that a settings page
  shows a list instead of a number. `ShaderRegistry::ParameterInfo::options` and the map of `shaderInfo()` have them.
  An older release does not load a pack that has the key.
  ([workspace#28](https://github.com/phosphorworks/workspace/issues/28))
- phosphor-control: a page of a control module that has a `Category` can have an `Order`
  (`ModulePageMetadata::order`). Pages of different modules in one category then follow this number, on one scale with
  the `Order` of the modules there. A page without `Order` keeps its place after them.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))

### Changed

- **Breaking:** phosphor-rendering: add the virtual function `ShaderNodeRhi::draw()`, which `render()` calls with the
  viewport and the scissor of the item. This changes the ABI of `ShaderNodeRhi` and its subclasses.
- **Breaking:** phosphor-control: `ModuleHost` adds a private field for `setModulesPage()`. This changes the object
  layout, so consumers of `PhosphorControl` must rebuild.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- phosphor-control: a control module that has `Extensions` can have no `Pages`. Before, each module needed a page.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- **Breaking:** phosphor-control: `ModulePageMetadata` adds `order`. This changes the struct layout, so consumers of
  `PhosphorControl` must rebuild. ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- phosphor-control: the name of the category `window-management` is "Window management". An app that translates
  `PhosphorControl::ModuleHost` must change this source text in its catalogs.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- **Breaking:** phosphor-control: `ApplicationController`, `ModuleHost`, `ModuleContext`, `ModulePrepareContext`, and
  `SidebarRows` add private fields for shell module summaries, config files, shortcut tables, and `navModel()`. This
  changes their object layouts, so consumers of `PhosphorControl` must rebuild.
  ([workspace#55](https://github.com/phosphorworks/workspace/issues/55))
- **Breaking:** phosphor-surfaces: `SurfaceManagerConfig` adds `deviceLossMaxAttempts`,
  `deviceLossInitialBackoffMs` and `deviceLossMaxBackoffMs`. This changes the struct layout, so consumers of
  `PhosphorSurfaces` must rebuild. ([workspace#306](https://github.com/phosphorworks/workspace/issues/306))
- **Breaking:** phosphor-config: `HostDescriptor` adds `capabilities`. This changes the struct layout, so consumers of
  `PhosphorConfig` must rebuild. ([workspace#195](https://github.com/phosphorworks/workspace/issues/195))
- **Breaking:** phosphor-control: `ModuleExtensionMetadata` and `ModuleHost::ActiveExtension` add `icon`. This changes
  their struct layouts, so consumers of `PhosphorControl` must rebuild.
  ([workspace#195](https://github.com/phosphorworks/workspace/issues/195))
- **Breaking:** phosphor-config: remove `HostDescriptor::busName` and the key `BusName` of a host descriptor. A
  descriptor must have a `SocketRole`. `HostDirectory` skips a descriptor that has only a `BusName`, with a warning.
  This changes the struct layout, so consumers of `PhosphorConfig` must rebuild.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** phosphor-config: `HostDescriptor` adds the optional member `configVersion`. This changes the struct
  layout, so consumers of `PhosphorConfig` must rebuild.
  ([workspace#26](https://github.com/phosphorworks/workspace/issues/26))
- phosphor-rules: a wrong rule in the file of `RuleStore` keeps its version from before, and all other rules count. When
  there is no version from before, the store leaves the whole rule out. Before, one wrong action went away alone, and a
  flag with a wrong type got its default. A save no longer drops the wrong entry from the file. A file whose `rules` is
  not a list changes nothing, and no save replaces it.
  `Rule::isValid()` refuses an action with a param that the action does not declare. It also refuses a match with a value
  of the wrong type for its field, such as a word for a field that is true or false.
  ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- **Breaking:** phosphor-ipc: `PhosphorIpcCli` exits with 3 when there is no connection, and with 4 when no answer comes
  in time. Both were 1. It reads the schema before a call, so the names of the arguments count and the schema gives
  their types. `call` and `subscribe` split the name at the last dot. A call waits for the `timeoutMs` of the function.
  `Program` and `runCommand()` have a new member and parameter, so rebuild the programs that use them.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** phosphor-ipc: a line of `subscribe` has the members `target`, `event` and `args`, in place of the frame
  of the protocol. `subscribe` ends with exit code 1 when the server ends the subscription.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: the schema of a target has a C++ method with default arguments one time, with `"optional": true` at each
  parameter that a call can leave out. Before, it had one function for each number of arguments. The manifests of
  phosphor-mcp-ipc work as before.
  ([workspace#208](https://github.com/phosphorworks/workspace/issues/208))
- **Breaking:** phosphor-rules: `RuleStore` adds merge-baseline and load-state members, which changes its object layout.
  Rebuild consumers of `PhosphorRules`. `RuleStore::save()` now acquires `PhosphorFsLoader::FileLock`, re-reads disk,
  runs a 3-way merge by rule ID and rule field, and keeps unknown top-level JSON keys.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-config: `PhosphorConfig` now links `PhosphorFsLoader` privately. `JsonBackend` and
  `MigrationRunner::runOnFile()` now acquire `PhosphorFsLoader::FileLock` around disk flushes and schema migrations
  to serialize concurrent writers.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- **Breaking:** phosphor-control: `ModuleMetadata` adds `appName`, `license`, `sourceUrl` and `documentationUrl`, from the
  keys `AppName`, `License`, `SourceUrl` and `DocumentationUrl`. A host can show them where it names the apps.
  `ModuleHost::moduleSummaries()` and `ModuleReleaseNotes` name a module with `AppName` by it. The sidebar keeps
  `Name`. This changes the struct layout, so consumers of `PhosphorControl` must rebuild.
  ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- **Breaking:** phosphor-control: `ModuleMetadata` adds `version`, `appDirectory`, `releaseNotes`, and `issuesUrl`
  fields. This changes the struct layout, so consumers of `PhosphorControl` must rebuild.
  ([workspace#60](https://github.com/phosphorworks/workspace/issues/60))
- **Breaking:** phosphor-ipc: `IpcRouter`, `IpcTarget`, `IpcCallContext::Call` and `IpcPendingReply` have new
  members, `IpcSchemaGenerator::schemaFor()` has new parameters, and the router and the client are now in
  `libPhosphorIpcCore`. Rebuild each program that uses them.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** phosphor-audio: remove `CavaSpectrumProvider`, `SpectrumFrameParser`, `SpectrumOptions::inputMethod`,
  and `inputMethodFromSetting()`. `PhosphorAudio` now links `libpipewire-0.3 >= 1.0.0` privately behind a pimpl and
  captures desktop monitor audio natively. Rebuild consumers against `PipeWireSpectrumProvider`.
  ([workspace#191](https://github.com/phosphorworks/workspace/issues/191))
- **Breaking:** phosphor-animation: `AnimationUniformExtension` grows from 768 to 848 bytes, so the animation UBO grows
  from 1440 to 1520 bytes, with `iCoverCount` at UBO offset 1440 and `iCoverRects` at 1456. Update the host and
  phosphor-shader-packs together.
  ([workspace#318](https://github.com/phosphorworks/workspace/issues/318))
- **Breaking:** phosphor-animation: `AnimationUniformExtension` grows from 720 to 768 bytes, so the animation UBO grows
  from 1392 to 1440 bytes. phosphor-pointer: the pointer UBO grows from 1280 to 1344 bytes. phosphor-surface:
  `SurfaceUniforms` grows from 672 to 736 bytes, and the generated `main()` of a surface pack uses
  `PHOSPHOR_FINALIZE_COLOR`. Update the host and phosphor-shader-packs together.
  ([workspace#328](https://github.com/phosphorworks/workspace/issues/328))
- **Breaking:** phosphor-animation: `AnimationUniformExtension` grows from 704 to 720 bytes, so the animation UBO
  grows from 1376 to 1392 bytes. The new `iOldAnchorRectInTexture` at UBO offset 1376 gives the UV sub-rect of the
  card within the old-content snapshot, and `setIOldAnchorRectInTexture()` sets it. It is (0, 0, 0, 0) by default,
  and `oldColor()` of phosphor-shader-packs then uses `iAnchorRectInTexture`. A host that binds the animation UBO
  must bind 1392 bytes for packs that declare the new field.
  ([workspace#162](https://github.com/phosphorworks/workspace/issues/162))
- **Breaking:** the test isolation (`cmake/PhosphorTestIsolation.cmake`) gives a test only the MIME database and
  the Vulkan drivers and explicit layers of the system data. A test that reads other data names its folders with
  `phosphor_add_test_data_dirs()`, or with `DATA_DIRS` of `phosphor_gtest_discover_tests()`. A test that sets
  `XDG_DATA_DIRS` in its `ENVIRONMENT` or `ENVIRONMENT_MODIFICATION` now stops the configure.
- **Breaking:** phosphor-config: `HostDescriptor` has the new member `socketRole`. This changes the struct layout, so
  a program that uses it must be rebuilt.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** `PhosphorTestIsolation.cmake` also sets `PHOSPHOR_PLACEMENT_SOCKET` to a path in the XDG sandbox of
  each test, so that no test reaches the placement interface of the running session.
  `phosphor_check_test_isolation()` stops the configure when a test has no such variable, so a tree with a test
  environment of its own must set it.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** `PhosphorTestIsolation.cmake` sets `PHOSPHOR_APPEARANCE_SOCKET` to a path in the XDG sandbox of
  each test, where nothing listens. A test that loads the design tokens of phosphor-components then never follows
  the colors of the desktop shell that runs on the machine. `phosphor_check_test_isolation()` stops the configure
  when a test has no such variable, so a tree with a test environment of its own must set it. The README of
  phosphor-ipc names `phosphor-appearance` as the socket name of the appearance of the desktop shell.

### Removed

- **Breaking:** phosphor-protocol: remove `ClientHelpers.h` (`daemonClient()`, the namespace `ClientHelpers` and
  `lcPhosphorProtocol()`). It called the D-Bus service of the placement, which no longer exists. For another service,
  use `PhosphorDBus::Client`. ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** phosphor-screens: remove `ScreenResolver` and `ResolverEndpoint` (`Resolver.h`). They asked a D-Bus
  service that no longer exists. Use `ScreenManager::effectiveScreenAt()` in the process that owns the manager.
  `PhosphorScreens::PhosphorScreens` no longer links `PhosphorProtocol::Types`, so a consumer that needs it must link
  it. ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- **Breaking:** phosphor-screens: remove `DBusScreenAdaptor` (`DBusScreenAdaptor.h`). `PhosphorScreens` keeps
  `PlasmaPanelSource`, and now links `Qt6::DBus` privately.
  ([workspace#209](https://github.com/phosphorworks/workspace/issues/209))
- **Breaking:** phosphor-compositor: remove `DBusPlacementTransport` (`DBusPlacementTransport.h`). Compositor hosts
  implement `IPlacementTransport` over their own IPC transport or an in-process adapter.
  ([workspace#209](https://github.com/phosphorworks/workspace/issues/209))
- **Breaking:** phosphor-shortcuts: remove `BackendHint::DBusTrigger` and `DBusTriggerBackend`
  (`org.Phosphor.Shortcuts.TriggerAction`). `createBackend(BackendHint::Auto)` now returns `nullptr` when no session
  bus is available or neither KGlobalAccel nor the XDG Desktop Portal is registered.
  `createBackend(BackendHint::KGlobalAccel)` also returns `nullptr` when built without `KF6::GlobalAccel`.
  ([workspace#209](https://github.com/phosphorworks/workspace/issues/209))
- **Breaking:** phosphor-registry: remove `IOSDFactory` (`IOSDFactory.h`). No surface used it.

### Fixed

- `phosphor-rendering`: a shader item stays inside a parent that clips to an upright rectangle, for example a view that
  scrolls. Before, it painted over the items around that parent.
- phosphor-shortcuts: the portal backend gives the portal the list of the shortcuts and reads the keys in its answer.
  QtDBus refused the type of the list. ([workspace#462](https://github.com/phosphorworks/workspace/issues/462))
- phosphor-shortcuts: the shortcuts come back when the portal starts again or another one takes its place. The backend
  registers the app id of the program with each portal, which refuses a program without one.
  ([workspace#467](https://github.com/phosphorworks/workspace/issues/467))
- phosphor-shortcuts: a shortcut that has no key in the portal says so.
  ([workspace#462](https://github.com/phosphorworks/workspace/issues/462))
- phosphor-shortcuts: a global shortcut of the portal reaches the program. The backend listened on the path of its
  session, and the portal sends the signal from its own path.
  ([workspace#452](https://github.com/phosphorworks/workspace/issues/452))
- phosphor-shortcuts: the portal backend writes the preferred key in the form of the XDG shortcuts specification, such as
  `LOGO+a`. The portal of KDE refused the text form of Qt and offered each shortcut with no key.
  ([workspace#451](https://github.com/phosphorworks/workspace/issues/451))
- phosphor-shortcuts: the portal backend keeps one request open at a time. Changes during that time go out in one request
  when it ends. Each request carries every shortcut, because the portal of KDE forgets the ones that a request leaves
  out. ([workspace#449](https://github.com/phosphorworks/workspace/issues/449))
- phosphor-rendering: a shader item that covers only a part of a layer draws in its place. Before, it drew at its
  position in the window, which often is outside the layer, so nothing was visible.
  The node also draws the size that its item had at the sync, not a size that changes during the frame.
  ([workspace#464](https://github.com/phosphorworks/workspace/issues/464))
- phosphor-paths: `commonTranslationDirs()` also gives the folder `phosphor-works/translations` of each XDG data root,
  after the one beside the program. So an app finds the shared catalogs when the package of another app owns them and has
  a prefix of its own, as with Nix. ([workspace#461](https://github.com/phosphorworks/workspace/issues/461))
- phosphor-control: a page that a module puts in a category while the app runs goes before the page of a refused module,
  as after a restart. ([workspace#57](https://github.com/phosphorworks/workspace/issues/57))
- phosphor-wayland: a second `setSelection()` of a `ClipboardDevice` replaces the first one with no empty clipboard
  between them. ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: a read of `ClipboardDevice` fails when the system gives the program no more files. Before, it could
  end the connection to the compositor, and Qt then ended the program.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: a slot can delete a `ClipboardDevice` also when its seat goes away. The types of
  `selectionChanged()` stay as they are for the whole slot, also when it deletes the device or starts a read. Before,
  both used memory that was already free.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: `ClipboardDevice` reads in a thread of its own. Before, a program that owned the clipboard through
  Qt and also read it with this device stopped at content above the size of a pipe, usually 64 KiB. With Qt 6.11 it
  waited forever. With Qt 6.12 it waited 5 seconds, and the content came cut.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: a program that an app starts no longer inherits the `QT_WAYLAND_SHELL_INTEGRATION` that
  `registerLayerShellPlugin()` set. Another Qt program did not find the plugin, and stopped or fell back to X11. The
  library now restores the value of the session before the `QGuiApplication` constructor returns. A call after that
  sets nothing. The function is no longer inline, so rebuild an app to get this.
- phosphor-wayland: `ClipboardDevice` destroys the offers of the primary selection of ext-data-control. Before, each
  text that the user marked left one in the client and in the compositor until the next change of the clipboard.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: `ClipboardDevice` gives the other program a pipe that waits when it is full. Before, a program with
  no check for a full pipe stopped after 64 KiB, and the device gave the cut content as a complete one.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-wayland: a program that pastes from a `ClipboardDevice` and stops early no longer ends the program of the
  device with SIGPIPE.
  ([workspace#287](https://github.com/phosphorworks/workspace/issues/287))
- phosphor-control: `ExtensionSlot`, `TabExtensionSlot`, `SettingsCard`, `SettingsRow` and `SettingsReorderList` no
  longer call a function of a page that is already closing. Before, QML wrote "attempted to evaluate a function in an
  invalid context" to the log.
- phosphor-paths: `moveTreeContents()` moves each symbolic link as a link, also one to a directory or to nothing. The
  link keeps its target, or points to the moved one when the target is in the same tree.
- phosphor-compositor: `PlacementScreenChangeHandler` tells the state of a window at the last departure of its output.
  Before, it told that of the first one, for as long as the window waited for the output. When a window has a state for
  two outputs, that of the last change goes first. An engine needs this to keep the place of a window when the output
  goes away a second time.
- phosphor-compositor: `PlacementScreenChangeHandler::noteParkDropped()` also takes the name of the output, which the
  settle rows give as its uuid. Before, the old state of a window stayed after its place ended.
- phosphor-config: a save after a failed migration no longer marks the old settings file as current. Before, a program
  that could not migrate its file, for example because another program held the lock, wrote the new version into it with
  the next save. The settings of the old version were then never migrated, and the program used its defaults for them.
  The file now stays without a version, and the next start migrates it.
- phosphor-compositor: `PlacementScreenChangeHandler` does not report a window that was on no output before a change of
  the outputs. Before, it told that the window left an output that went away. The engine then made the window float on
  an output that tiles.
- phosphor-compositor: `PlacementScreenChangeHandler` tells which output a window left, also when no output was on in
  between. Before, the engine made each window with a tile float when the only monitor went away and came back.
- phosphor-ipc: `IpcRouter::stop(IpcRouter::StopMode::Flush)` writes what each client can take before it returns. A
  program that stops its router after its event loop ended then delivers its last answers. Before, each turn of the
  event loop wrote only one block, and without a turn nothing went out.
  ([workspace#201](https://github.com/phosphorworks/workspace/issues/201))
- phosphor-config, phosphor-rules: `JsonBackend` and `RuleStore` do not write over a file that is empty or holds only
  white space, also when they start on it. Before, a program that started on such a file wrote only its own change into
  it. Another program that still ran with the settings then lost them. A missing file accepts writes as before.
  ([workspace#251](https://github.com/phosphorworks/workspace/issues/251))
- phosphor-wayland: `ForeignToplevelManager` lists the windows that are open when the program starts. Before, the
  integration bound `zwlr_foreign_toplevel_manager_v1` when Qt started. The first events came before the manager
  listened, so a shell that started again did not know the open windows.
- phosphor-wayland: each `ForeignToplevelManager` has its own object of the protocol. Before, a second manager in a
  process listed no windows, and the end of one manager stopped the events of the other one.
- phosphor-wayland: a lock surface and a layer surface request the output of the screen that they were given. Before, Qt
  moved a window without a position to the screen at 0,0. With two monitors, both lock surfaces then requested the same
  output, and the compositor ended the client for `duplicate_output`.
- phosphor-wayland: the lock surface of an output that goes away gets no second surface on another output.
- phosphor-rules: `RuleStore::setAllRules()`, `setRuleEnabled()` and `setRulePriority()` no longer answer true for rules
  that an earlier refused save did not write. They try to write them again. `rulesChanged(true)` tells when the file
  gets them.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-ipc: `variantToJson()` keeps each digit of an integer in the range of `qint64`, and `PhosphorIpcCli` prints
  it. Both rounded an integer above 2^53. An unsigned value above that range becomes the nearest double.
  `PhosphorIpcCli` refuses a larger value for an argument of the type `integer`.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: on Linux, `IpcClient` and `PhosphorIpcCli` send nothing to a server that runs as another user.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: `IpcRouter::start()` fails for a path that is too long for a socket. With a long file name, it could
  succeed on a path that no client can connect to.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: a client that waits for a server with a full queue no longer uses a whole processor core.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: `PhosphorIpcCli` escapes the control characters 0x7F to 0x9F, and each text of the server goes through
  the filter of the terminal. ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: `PhosphorIpcCli` exits with 1 when it cannot write a result, for example to a full disk. It exited
  with 0. ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-ipc: `variantToJson()` and a direct `IpcRouter::invoke()` end for a list that contains itself, which a script
  object makes that holds a list property of a C++ object. Before, the result had thousands of levels, and no client
  could read it. A result with more than 512 levels (`MaxVariantNesting`) fails its call with `INVOCATION_FAILED`.
  ([workspace#199](https://github.com/phosphorworks/workspace/issues/199))
- phosphor-config: `JsonBackend` now keeps the last readable document and sets `loadFailed()` when a reload finds a
  blank file after prior settings existed. A subsequent flush refuses to overwrite the file while an editor saves in
  place.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-rules: `RuleStore` now keeps the prior rule set on a missing, blank, or corrupt `rules.json` reload. It
  refuses saves when disk holds a corrupt file or a blank file over prior rules.
  ([workspace#198](https://github.com/phosphorworks/workspace/issues/198))
- phosphor-control: the description of a `SettingsRow` and the caption of an `ExtensionFrame` have the font of the app.
  They take only their size from the small font of the desktop, and are never larger than the normal text.
- The embedded install (`phosphor_install_embedded`) installs the notices and data of a static library that the app
  links. Before, it dropped them with no message, so an app could ship a library without its license.
- The test isolation (`cmake/PhosphorTestIsolation.cmake`) gives each test an `XDG_DATA_DIRS` of its own sandbox.
  Before, a test could load data that a package installed, such as scripted algorithms, and pass locally but fail
  in CI.
- The link closure of `cmake/PhosphorSuite.cmake` follows the targets in a generator expression, such as
  `$<LINK_ONLY:...>`, which a static library exports for a PRIVATE link. It also follows the targets in an
  expression that holds a `;`. The embedded install (`phosphor_install_embedded`) and the seam stamp
  (`phosphor_stamp_seam_plugin`) left out a library that only such a link reached.
- phosphor-animation: the cleanup slot of `SurfaceAnimator` for a destroyed surface no longer casts the argument of
  `QObject::destroyed` to `Surface`. The object is a plain `QObject` at that point, so the cast was undefined
  behavior, which UBSan reported at shutdown. The slot takes the pointer from its capture and uses it as a key only.
- phosphor-layout-api: the cleanup slot of `CompositeLayoutSource` for a destroyed source compares the stored
  pointers with its captured copy. It converted each stored `ILayoutSource*` to `QObject*`, which is undefined
  behavior for the pointer of the object that is being destroyed.
- phosphor-geometry: the pairwise fallback of `enforceMinSizes` now passes room along a stack. A zone at its own
  minimum relays: it takes room from its far side and passes it on. Each round moves the room one zone further, so
  a short zone gets room from any distance. Before, the zone stayed short although the minimums fit, for example in a
  sidebar stack beside a main zone that spans every row. A relay passes on only the room that the short zone still
  needs. A short zone with relays on each side takes the room from one side only. Two short zones side by side each
  get their room. Zones across one edge move together, so they hold only the room of the smallest of them. The
  fallback counts the relay chains in one pass and collects the zones of a steal with a worklist. The benchmarks
  `benchmarkEnforceMinSizes_200ZoneStack_RelayChain` and `benchmarkEnforceMinSizes_200ZoneStaggeredEdge` cover
  200 zones.
- phosphor-geometry: a steal of the pairwise fallback moves the edge in each zone that holds it and overlaps, across
  the edge, a zone that moves. A zone in another column whose edge only lines up keeps its rect. Before, the steal
  moved that zone too, which could push it below its minimum. Then the two columns moved the edge back and forth, and
  the short zone stayed short. The steal also stops at the minimum of each zone that gives room, not only at the
  minimum of the donor. A zone that moves with the donor and stops the steal at its minimum takes the rest from its
  far side, as the donor does. Before, nothing asked that zone for room, and the short zone stayed short. When a short
  zone and a relay ask the same zone for room, the short zone goes first. The steal finds the zones across an edge
  also when an inner gap separates them, and each zone keeps its own gap.
- A configure tries the download of CPM.cmake again after a network fault, and the fetch script
  (`-DPHOSPHOR_DEPS_FETCH=<dir>`) does the same for each archive. Each makes three tries at most. A 404 or a wrong
  hash still stops it at once.

## [0.4.0] - 2026-12-19

### Added

- phosphor-wayland: add `XdgActivation` (`XdgActivation.h`), a client of `xdg-activation-v1`. It requests an
  activation token with the app ID, the surface and the serial of the input event, and gives the token as a
  `QFuture<QString>`. It binds the protocol through Qt's own registry, so it works with any Qt Wayland shell
  integration and waits for nothing. It binds again when Qt reconnects to a restarted compositor. A canceled future
  ends its request. It sends no app ID longer than 255 bytes or with control characters, and it refuses a token that
  is too long, not valid UTF-8 or has control characters.
- phosphor-wayland: add `OutputPowerManager` (`OutputPowerManager.h`) wrapping `zwlr_output_power_manager_v1` for
  per-output DPMS power state tracking, hotplug lifecycle management, and `setOutputPower()` / `setAllOutputsPower()`
  requests.
- phosphor-protocol: add `StripPreviewKey::Link`, `StripModelKey::Link`, and `ScrollColumnGroupKey` constants in
  `ServiceConstants.h` for linked-column strip payloads.
- phosphor-protocol: add zero-allocation `bypassReasonFromWireString(QStringView)` overload in `DragTypes.h`.
- phosphor-animation: add zero-allocation view helper `ProfilePaths::parentPathView(QStringView)`.
- phosphor-identity: add zero-allocation view helpers `WindowId::extractAppIdView()`,
  `WindowId::extractInstanceIdView()`, and `VirtualScreenId::extractPhysicalIdView()`.
- phosphor-layout-api: add zero-allocation `QStringView` overloads in `LayoutId.h` (`isAutotile()`, `isScrolling()`,
  `isScrollingFamily()`) and `ScreenClassification::fromString(QStringView)`, plus `extractAlgorithmIdView()` and
  `extractTemplateIdView()`.
- phosphor-overlay: add `OverlayShellStore`, `ShellHandle`, and `ShellHot` in `OverlayShellStore.h`, plus
  `ShellHost::store()`, `ShellHost::handleFor()`, and `ShellHost::stateForHandle()`. Per-screen overlay state now lives
  in a QObject-free generational slot map with dense parallel arrays and single-owner `std::unique_ptr<ShellState>`
  storage.
- phosphor-service-idle: add `IdleStore`, `IdleHot`, `IdleInhibitHandle`, `IdleStageSpec`, `IdleInhibitResult`, and
  `IdleTransition` in `IdleStore.h`. The sorted stage ladder and generational idle-inhibition slot map now live in a
  QObject-free, Wayland-free store. `IdleService::store()` exposes read-only access.
- **Breaking:** phosphor-animation: split a Qt Quick-free `PhosphorAnimation::Shaders` (`PhosphorAnimationShaders`)
  target out of `PhosphorAnimation`. `AnimationShaderEffect`, `AnimationShaderRegistry`, `AnimationUniformExtension`,
  `ShaderProfile` and `ShaderProfileTree` move into it, and `PhosphorAnimation` links it publicly. Extend
  `AnimationUniformExtension` from 672 to 704 bytes (1376-byte total animation UBO) with `iLayerRectInTexture`,
  `iWindowOpacity`, `iHasSurfaceLayer`, and `iOutputLinearColor`. This is an ABI layout change. Rebuild consumers and
  pair with matching `phosphor-shader-packs`.
- **Breaking:** phosphor-rendering: add `setExternalUserTexture()`, `clearExternalUserTexture()`,
  `setExternalBackdropTexture()`, `clearExternalBackdropTexture()`, `setBakedShaders()`, `setBakedBufferShaders()`,
  `setBlendMode()`, `setBufferTextureFormat()`, and `clearBufferTextureFormat()` on `ShaderPass`. This is an ABI layout
  change. Rebuild consumers.
- phosphor-registry: add `Registry<T>::contains()` for existence checks without `std::shared_ptr` reference-count
  changes, and add `PathKeyedOverrides<T>::findOverride(QStringView)` for zero-allocation prefix lookups.
- phosphor-surface: add `SurfaceShaderRegistry::pack()` to borrow a registered `SurfacePack` without copying
  `SurfaceShaderEffect` and its parameter lists.
- phosphor-compositor: add `TilingBatchPlanner` (`PlacementTilingPlan.h`) and `PlacementTilingHandler`
  (`PlacementTilingHandler.h`) for shared tiling batch planning, managed-screen tracking, cross-output transfers, and
  untile reconciliation. Both operate over `IHost` and `IPlacementTransport`.
- phosphor-rendering: add `setAudioSpectrumSpan(std::span<const float>)` on `ShaderPass`, `ShaderNodeRhi`, and
  `ShaderEffect`, and `ZoneUniformExtension::updateFromZonesSpan(std::span<const ZoneData>)`.
- phosphor-audio: add `SpectrumFrameParser` in `SpectrumFrameParser.h` for QObject-free streaming ASCII bar parsing
  and EMA smoothing with fixed-capacity storage and zero steady-state heap allocations. Add
  `CavaSpectrumProvider::spectrumSpan()`.
- phosphor-geometry: add `std::span` overloads for `enforceMinSizes()`, `clampZonesToScreen()`, `removeRectOverlaps()`,
  `directionalNeighbor()`, and `edgeMostRect()`. `enforceMinSizes()` uses a 4 KiB stack arena for zero heap allocations
  up to 64 zones, and spills to heap allocation past 64 zones. `rectToJson()` formats directly with `std::to_chars`
  instead of building a JSON DOM.
- phosphor-config: add `CompiledSchema`, `KeyHandle`, and `GroupHandle` in `CompiledSchema.h` for O(1) schema lookup
  and precomputed defaults. Add `Store::keyHandle()`, `Store::read<T>(KeyHandle)`, `Store::compiledSchema()`, and
  direct single-key read hooks on `IBackend` and `JsonBackend` with a bounded group-object cache.
- phosphor-rules: add `CompiledRuleTable`, `RuleMatchCache`, and `RuleCacheHandle` in `CompiledRuleTable.h`.
  `RuleEvaluator` compiles enabled rules into flat 16-byte short-circuit instructions and Structure-of-Arrays action
  tables with interned slot IDs. `RuleEvaluator::compiledTable()` and `RuleEvaluator::matchCache()` expose read-only
  access to the compiled table and match cache. `ActionRegistry::revision()` and `FieldRegistry::revision()` track
  registration changes.
- phosphor-animation: add `AnimationController<Handle>` (with per-call `profileOverride`, `resolveMaxLifetimeMs()`,
  `reapAllAnimations()`, `hasAnimationsIntersecting()`, and `hasAnimationMatching()`) and `StripMotionSampler` to
  `PhosphorAnimation::Core` for shared window and strip motion handling.
- phosphor-compositor: add `PlacementSnapAssistHandler`, `PlacementSnapHandler`, and `PlacementScreenChangeHandler` on
  `IHost` and `IPlacementTransport`, add `IHost` support to `SnapAssistFilter` and `DecorationManager`, and add
  `ScrollDecisions::hiddenLayoutStep()`. Add `IHost::findWindowByStableId()` and `GeometryApplyFlags::Raw`, and
  update `DecorationManager` to use them.
- phosphor-rendering: `PhosphorRendering::Core` (`PhosphorRenderingCore`, `PhosphorRenderingCoreConfig.cmake`), a
  Quick-free core target with `ShaderPass` and `ShaderCompiler` linking only `Qt6::Core`, `Qt6::Gui`,
  `PhosphorShaders::PhosphorShaders` (plus private `Qt6::GuiPrivate` and `Qt6::ShaderToolsPrivate`). `ShaderNodeRhi`
  adapts `ShaderPass` to `QSGRenderNode`, and `PhosphorRendering` links `PhosphorRendering::Core` publicly. In a build
  of phosphor-rendering alone, `PHOSPHOR_RENDERING_QUICK=OFF` builds only the core target. The full tree keeps it on.
- phosphor-animation: `PhosphorAnimation::Core` (`PhosphorAnimationCore`), a Quick-free shared library for the motion
  runtime (`AnimatedValue`, `Curve`, `Easing`, `Spring`, `MotionSpec`, `IMotionClock`, profiles, and loaders). It links
  only `QtCore`, `QtGui`, `PhosphorRegistry`, and `PhosphorFsLoader`. `PhosphorAnimation::PhosphorAnimation` links it
  publicly for backward compatibility.
- phosphor-compositor: add `IPlacementTransport.h` (`TransportReply`, `IPlacementTransport`) and
  `DBusPlacementTransport.h` for asynchronous transport between a compositor host and the placement runtime. Add
  `PlacementDragTracker.h` (`IPlacementDragObserver`, `PlacementDragTracker`) for host-agnostic drag tracking over
  `IHost`.
- phosphor-compositor: `HostTypes.h` (`WindowId`, `OutputId`, `TimerToken`, bitmask flag types, `WindowSnapshot`,
  `OutputSnapshot`) and `IHost.h` (`IHost`, `IHostObserver`), a typed compositor host interface with generational
  handles and flat value snapshots.
- phosphor-compositor: the pure placement decision headers `CentringDecisions.h`, `DesktopArrivalParks.h`,
  `DesktopMoveStash.h`, `DragPolicyTransition.h`, `GestureEndDecisions.h`, `MinimizeFloatMarks.h`,
  `PixelSizeDecisions.h`, `PlacementStatement.h`, `PreTileDecisions.h`, `RunningWindowsDecisions.h`,
  `ScrollDecisions.h`, `StackDecisions.h`, `StripKeys.h`, `UntileDecisions.h`, `WindowContextEdge.h`,
  `WindowContextHold.h`, `WindowFlagEdges.h` and `WindowScreenDecisions.h`. Out-of-process and in-process compositor
  hosts share these decisions.
- phosphor-layer: `ILayerShellTransport::createWindow()` (with `WindowCreateArgs`) and `providesWindows()`. A transport
  can give the `QQuickWindow` that a `Surface` renders into, such as an offscreen window on a `QQuickRenderControl`.
  `Surface::rootItem()` gives the root item of Item-rooted content. phosphor-overlay: `ShellState::shellRoot()` gives
  the root item of an Item-rooted shell.
- phosphor-control: `PageController::coveredPageIds()`. A page that stands in for other pages, such as a condensed
  page of a group, takes in the domains attached to them: their dirty mark, their Reset and their Discard.
- phosphor-control: `ApplicationController::canResetPage()` and `StagingDomain::supportsReset()`. A host shows the
  Reset of a page only when the page or a domain attached to it supports a reset. `ConfigPageController` supports it.
- phosphor-control: `PageController::discardPage()`, which `ApplicationController::discardCurrentPage()` calls. It
  calls `discard()`. A page whose `discard()` does nothing, because another domain reloads the page in the same
  `discardAll()`, overrides it to discard its own edits.
- phosphor-control: `ApplicationController::discardCurrentPage()` and `isPageOwnDirty()`. A Discard of the current
  page discards its controller and the dirty domains attached to it. It does not change the other pages or the pages
  under it.
- phosphor-rules: the `windowTag` window field (`Field::WindowTag`, `WindowQuery::windowTag`), the tag that an app gives
  a toplevel through the xdg-toplevel-tag-v1 protocol. `BuiltinFieldCount` is now 38.
- phosphor-control: group pages in the metadata of a control module (`"Group": true`). A group is a node with no QML
  and no controller. The host shows it while one of its children shows.
- phosphor-control: collapsible pages in the metadata of a control module (`"Collapsible": true`). A page stays
  collapsible when its module binds it.
- phosphor-control: `ModuleHost::setPrimaryModule()`. The root pages of the primary module go to the top level of
  the sidebar, with no module node.
- phosphor-control: `ModuleContext::attachDomainToPage()`. A headless domain of a module counts toward the dirty mark
  and the reset of one of its pages.
- phosphor-control: `ModuleContext::omitPage()` and `ModuleHost::omittedPages()`. A module leaves out a declared page
  and its descendants, which then leave the sidebar, search and keyboard navigation.
- phosphor-control: `PageRegistry::setPageHidden()`. It takes a page and its descendants out of both modes.
- phosphor-control: `SearchProviderNotifier` and the `ModuleContext::registerSearchProvider()` overload that takes
  it. Its `entriesChanged` signal makes the host rebuild the search index.
- phosphor-control: `ModuleContext::application()`, which gives a module the `ApplicationController` of its host.
- phosphor-control: `ModuleTestHost` accepts groups, collapsible pages, omitted pages and attached domains, and
  reports a search entry of a provider on a group.
- phosphor-control: `phosphor-control-metadata` and `ModuleMetadata::parse()` know `Group` and `Collapsible`, and
  refuse a value that is not a bool.
- phosphor-control: `ApplicationController::notify()`. `SettingsAppWindow` shows the text as a passive
  notification.
- phosphor-control: `Notice`, `ApplicationController::addNotice()` and `ModuleContext::registerNotice()`.
  `SettingsAppWindow` shows a banner above the page for each notice while its text is not empty. The banner shows
  `Notice::displayText`, the text and the detail escaped as rich text, so markup in them shows as it is.
- phosphor-control: `ApplicationController::addUnsavedChangesMessage()` and
  `ModuleContext::setUnsavedChangesMessage()`. `UnsavedChangesFooter` shows the text in place of "Unsaved changes"
  when the window sets no message of its own.
- phosphor-control: `PageToggle`, `ApplicationController::setPageToggle()` and `ModuleContext::setPageToggle()`. The
  sidebar row of the page, a group included, shows a switch that asks its owner for a change. Turning it off can ask
  the user first (`uncheckConfirmation`), with the words of the toggle for the title and the button
  (`uncheckConfirmationAction`). The sidebar goes up one level when the switch of the page whose children
  it shows goes off.
- phosphor-control: `ApplicationController::isPageDirty()` and `dirtyPagesChanged`. A page is dirty when it, a domain
  attached to it or a page under it is dirty. With `Sidebar.dirtyBadges`, each row shows a dirty badge from it.
- phosphor-control: `ApplicationController::setSidebarHeader()` and `ModuleContext::setSidebarHeader()`. The sidebar
  shows the component at the top when the app sets no `headerContent`. The host shows the header of its primary
  module only.
- phosphor-control: `ModuleHost::pageToggles()`, `notices()`, `unsavedChangesMessage()` and `sidebarHeader()`, and
  `ModuleContext::isPrimaryModule()`. `ModuleTestHost` reports a sidebar header whose QML source does not exist and
  a page toggle or notice that the module deleted while it loaded.
- phosphor-control: the mode gate of `ApplicationController`. It runs when a mode flip or
  `PageRegistry::setPageHidden()` takes away the current page. The controller then moves to the first page in this
  list that exists.
  1. The counterpart of the page, when that page is allowed.
  2. The first visible page under the nearest allowed ancestor.
  3. The first visible page of the sidebar.

  The page that it leaves is not added to the back history. A pending anchor stays only on the counterpart. A page
  that its module omits when the user opens it is left at once.
- phosphor-control: `ConfigPageController::refreshDirty()` and `resyncDirty()`. A subclass whose `isDirty()` reads
  other state runs `refreshDirty()` when that state changes. It runs `resyncDirty()` at the end of its constructor, or
  when it attaches that state.
- phosphor-control: the settings page kit in `org.phosphor.control`. It has `SettingsCard`, `SettingsRow`,
  `SettingsSwitch`, `SettingsSlider`, `SettingsSpinBox`, `SettingsButtonGroup`, `WideComboBox`, `ColorButton`,
  `SettingsSeparator`, `ExpandChevron` and `SettingsFlickable`. `SettingsFlickable` implements the `revealAnchor()`
  contract of `PageHost`. The pages of a control module and the sections that a host adds to them use these parts.
- phosphor-control: `holdHistoryInput()` and `releaseHistoryInput()` of `SettingsAppWindow`. A page holds the back and
  forward inputs of the window while it shows a dialog that does not block the input of the window. The inputs work
  again when every owner released its hold.
- phosphor-control: `sectionShown`, an optional `bool` property of a section in an `ExtensionSlot`. While it is false,
  the `ExtensionFrame` of the section hides with its caption. The `shownCount` of the slot counts the frames that show.
- The ABI stamp of seam plugins. `phosphor_install_targets()` records the repository of each library in the exported
  target properties `PHOSPHOR_REPOSITORY` and `PHOSPHOR_REPOSITORY_VERSION`. These are the name and version of the
  root `project()`. It also puts an ELF note with them in each shared library. `phosphor_stamp_seam_plugin()` in
  `cmake/PhosphorSuite.cmake` writes the list `"Abi"` into the metadata of a plugin. The list has the major.minor
  version of each repository of Phosphor libraries in the plugin's link closure.
- `phosphor_install_seam_plugin(<target> SEAM <name>)` in `cmake/PhosphorSuite.cmake`. It installs a seam plugin in
  `<Qt plugin dir>/phosphor-works/<name>`, with the ABI stamp. The run path goes to the library directory of its app
  (with `PHOSPHOR_EMBED_APP`), else to the libdir. `tests/seam-plugin-install` checks the run path and the stamp of
  both installs with readelf.
- phosphor-dbus: `SingleInstanceService` and `SingleInstanceIds`, for a program that runs once per session. The
  service claims a well-known name and exports an object. A second launch forwards its request to the running
  instance with `forward()`, without D-Bus activation. `SingleInstanceIds::forAppId()` makes the ids from an app id.
- phosphor-paths: `Translations.h`. `loadTranslations()` installs the Qt translation catalogs of an app and the
  shared catalogs of the suite from beside the program. `installTranslationCatalog()` installs one catalog from the
  first directory that has it. `appTranslationDirs()` and `commonTranslationDirs()` name the directories.
- phosphor-registry: `AbiStamp.h`. `loadedRepositories()` lists the repositories of the Phosphor libraries that the
  process has loaded, from their ELF notes. `parseAbiStamp()` and `abiMismatch()` read and compare a stamp.
- `phosphor_install_qml_module(<target> [EXPORT <set>])` installs the SHARED variant of a QML module: the backing
  library in the libdir, and the plugin, the qmldir and the type information in Qt's QML directory. Embedded, an app
  names the modules that its program loads with `phosphor_install_embedded(FOR <program> QML_MODULES <uri>...)`, and
  they install in `<libdir>/phosphor-works/<app>/qml`, which `phosphor_embedded_dirs(QMLDIR <var>)` gives.
- `phosphor_link_firewall()` (`cmake/PhosphorLinkFirewall.cmake`) fails the configure when a target reaches a
  forbidden target through its link closure, reaches a target outside an allowed set, or uses a target or an include
  directory of the app that added the tree.
- `PhosphorAnimation::PhosphorAnimationQmlShared`, the backing library of the SHARED `org.phosphor.animation`, is in
  the export set, so a program that links an installed phosphor-libs can link it.

### Changed

- phosphor-compositor: routes `PlacementScreenChangeHandler::reportCrossing()` through
  `WindowTracking.reportWindowScreenCrossing` and `PlacementSnapAssistHandler::asyncShow()` through
  `WindowTracking.getSnapAssistCandidates`.
- **Breaking:** phosphor-wayland: `BackgroundEffect` binds `ext_background_effect_manager_v1` through Qt's own registry,
  not through the phosphorwayland shell integration. Blur now works on every Qt Wayland window with any Qt Wayland shell
  integration. `instance()` waits for no answer of the compositor. `blurSupported` is false until the capabilities
  arrive, and `blurSupportedChanged` then reports them. A region set before that is sent when they arrive. It binds
  again when Qt reconnects to a restarted compositor. A second advertised manager takes over when the compositor removes
  the bound one, and blur goes on while its capabilities are on their way. `instance()` returns null without an
  application object.
- phosphor-protocol: return static `QStringLiteral` values from `toWireString(DragBypassReason)`, use `QStringLiteral`
  service constants in `ClientHelpers`, check environment switches directly through `std::getenv` without `QByteArray`
  allocations in `ServiceConstants.h`, use a fast base-10 ASCII check in `BridgeRegistrationResult::validationError()`,
  and guard `registerWireTypes()` with `std::call_once`.
- phosphor-compositor: optimize placement handlers and decision helpers for data-oriented hot paths.
  `PlacementTilingHandler`, `PlacementSnapHandler`, `TilingBatchPlanner`, `PlacementSnapAssistHandler`, and
  `PlacementScreenChangeHandler` use `QStringView` suffix and physical-screen lookups, stack-buffered output and
  desktop caches, hot bounds checks before visibility queries, and zero-allocation steady-state untile diffing.
  `PlacementSnapAssistHandler::buildCandidates()` runs in one host snapshot pass, `TriggerParser::parseTriggers()`
  streams `QDBusArgument` arrays directly and reads `QVariantMap` entries without copies, and `DecorationManager`
  uses stack buffers for bulk restore and rule clears. `WindowContextEdge::classify()`,
  `MinimizeFloatMarks::peersChanged()`, `ScrollDecisions::engineFlipScreens()`, `RunningWindowsDecisions`, and
  `StackDecisions::overlapRaiseSequence()` avoid temporary container allocations.
- phosphor-surface-quick: `SurfaceShaderItem::syncBackdropRect()` skips `wallpaperTexture()` when either backdrop rect
  is invalid. `SurfaceShaderItem::updatePaintNode()` skips `shaderSource()` reads when no reload is pending, skips
  `shaderError()` in `Status::Error`, and reads `shaderError()` once during the status check. `SurfaceShaderItem`
  probes local ASCII paths under 512 bytes on the stack during include and reload lookups, and spills other paths to
  heap storage. `SurfaceDecoration.qml` replaces recursive `_findShaderAnchor()` traversal with an iterative stack
  walk.
- phosphor-mcp-ipc: `McpIpcManifest::problem()` and `McpIpcManifest::parse()` track up to 32 tool names on the stack
  and check up to 32 parameter names inline, spilling to `QSet` past 32. `McpIpcManifest::parse()` scans each tool and
  annotation object once, pre-reserves lists, and formats indices only on errors. `McpIpcBridge` returns clean
  `peerText()` strings up to 256 characters without copying, uses a `constexpr` type table, and pre-reserves `tools()`.
  It also skips empty duplicate checks in `addTools()` and skips reading arguments for zero-parameter calls.
- phosphor-dbus: `SingleInstanceIds::forAppId()` builds object paths in one pre-sized pass. `Client::createCall()` and
  `SingleInstanceService::forward()` skip `setArguments()` when arguments are empty. `ObjectManager` uses direct
  metatype checks and cached D-Bus string names. It batch-demarshals `GetManagedObjects` replies before emitting
  `interfacesAdded` and guards callbacks against reentrant destruction with `QPointer`.
- **Breaking:** phosphor-animation: `AnimationController<Handle>` replaces its dual `std::unordered_map` tables with a
  paged generational slot pool (32 slots per page), a dense active index list, and a flat open-addressed lookup table
  with backward-shift deletion for zero steady-state heap allocations and O(1) generational validation per tick.
  `AnimatedValue<T, Space>` caches curve statefulness, stateful settle time, and the affine overshoot progress range per
  segment instead of running 49 curve evaluations on every `bounds()`, `sweptSize()`, or `sweptRange()` call. This
  changes the `AnimatedValue<T, Space>` layout and breaks the ABI. Rebuild code that uses `AnimatedValue`.
  `SurfaceAnimator` moves its internal tracks into a paged generational slot pool with inline
  `std::optional<AnimatedValue<qreal>>` storage, a reused tick snapshot buffer, and flat vectors for role configs and
  parked shader reuse. `ProfileTree`, `ShaderProfileTree`, `resolveShaderWithDefault()`, and
  `PhosphorProfileRegistry::resolveWithInheritance()` walk ancestor paths through `QStringView` with zero heap
  allocations, and `Profile::withDefaults()` and `CurveRegistry::create()` share `defaultFallbackCurve()`.
  `Easing::tryParse()` and `Spring::tryParse()` parse through `QStringView` and `std::from_chars` with zero heap
  allocations. `AnimationShaderRegistry::translateAnimationParams()` uses static texture-slot key tables, and
  `AnimationShaderEffect::operator==` compares `appliesTo` sets without heap copies.
- phosphor-identity: `WindowId::sameWindowInstance()`, `VirtualScreenId::extractIndex()`,
  `VirtualScreenId::samePhysical()`, and `VirtualScreenId::isVirtualScreenCrossing()` scan through `QStringView` with
  zero heap allocations. `WindowId::normalizeAppId()` and `WindowId::deriveShortName()` return unchanged lowercase
  ASCII and bare short names with zero heap allocations. `VirtualScreenId::make()` and `ScreenId::normalizeHexSerial()`
  format numbers with `std::to_chars` into single-allocation strings. `ScreenId::buildBaseId()` writes into a
  single-allocation string.
- **Breaking:** phosphor-channel (0.2.0): `Stream` replaces its `std::map` channel tables with sorted parallel vectors.
  It replaces its `std::set` scheduling queues with flat vectors and intrusive flags on `StreamWriter` and
  `StreamReader`. It replaces its `std::deque` event queue with a flat vector and read cursor. `StreamWriter` and
  `StreamReader` replace their frame deques with circular frame rings. Each ring retains idle string buffers up to 64
  KiB per slot and 256 KiB total. It releases larger buffers on pop and shrinks to 8 slots when empty past 64 slots.
  This changes the `Stream`, `StreamWriter`, and `StreamReader` layouts and breaks the ABI (`SOVERSION` 0.2). Rebuild
  code that uses `Stream`. `StreamWriter::tryWrite()` writes single-fragment frames up to `Options::fragment` directly
  into the output buffer when idle. `Stream` and `offerRing()` assemble packet headers, credit payloads, hellos, and
  ring offers on the stack.
- phosphor-control: `SearchRanker::foldForSearch()` uses a zero-allocation ASCII fast path for lowercase input and
  folds uppercase ASCII in one pass. `SearchRanker::editDistance()` uses a single stack row up to 127 UTF-16 code
  units and spills to heap storage past 127. `SearchRanker::closestTitle()` applies a length-difference bound and
  early-exit row pruning. `SearchRanker::rank()` stores up to 64 match indices on the stack, spills to heap storage
  past 64, and uses `std::partial_sort` for bounded limits. `ModuleMetadata::parse()` replaces `QRegularExpression`
  checks with zero-allocation character scanners and scans localizable text through `QAnyStringView`. It formats
  localized lookup keys in a stack buffer of 64 UTF-16 code units and spills to heap storage past 64. `SidebarRows`,
  `PageRegistry`, and `ExtensionSlotModel` reuse static `QString` keys and cache `ExtensionSlotModel::roleNames()`.
  `PageRegistry::pagesInTreeOrder()` keeps up to 64 pending indices on the stack and spills to heap storage past 64.
- **Breaking:** phosphor-layout-api: `CompositeLayoutSource` replaces its `QHash` of connection pairs with parallel
  connection arrays aligned with `m_sources`. This changes the `CompositeLayoutSource` layout and breaks the ABI.
  Rebuild code that uses `CompositeLayoutSource`. `CompositeLayoutSource::setSources()` filters up to 8 deduplicated
  sources on the stack and spills past 8 sources to heap storage. `CompositeLayoutSource::availableLayouts()` returns
  single-source results directly and moves detached previews during multi-source aggregation without detaching shared
  vectors. `ScreenClassification::fromJsonValue()` reads JSON strings through `QAnyStringView` without allocating a
  `QString`.
- **Breaking:** phosphor-overlay: `ShellHost` replaces raw owning `QHash<QString, ShellState*>` and `QSet<QString>`
  members with `OverlayShellStore`, and moves `ShellState`'s first-frame and keyboard-grab flags into `ShellHot`. This
  changes the `ShellHost` and `ShellState` layouts and breaks the ABI. Rebuild code that uses `ShellHost` or
  `ShellState`. `screenIds()` and `failureScreenIds()` return implicitly shared snapshots with zero steady-state
  allocations. `makePerInstanceRole()` formats the generation counter with `std::to_chars`. Surface watchers capture
  generational `ShellHandle` values and monotonic epochs instead of raw `ShellState*` pointers.
- phosphor-service-idle: `IdleService` and `IdleStateMachine` now delegate ladder state, generation guards, and
  inhibition tracking to `IdleStore`. `IdleService::stages()` caches its `QVariantList` view across reads for zero
  steady-state heap allocations, and signal paths guard reentrant teardown with `QPointer`.
- phosphor-packages: `Version`, `VersionRange`, `Source::parse()`, `isPackageId()`, `isIndexName()`, `isTreeHash()`,
  `PackageIndex`, and `Lock` replace `QRegularExpression` checks with zero-allocation character scanners.
  `AppProfile::checkFile()` checks binary signatures in one pass and matches suffixes against a `constexpr` table
  without lowercasing paths. `Tree::compute()` and `Tree::find()` compare paths in UTF-8 order without temporary UTF-8
  copies. `Tree::hashOf()` formats digests, sizes, and ASCII paths up to 256 bytes on the stack, spilling longer or
  non-ASCII paths to `QString::toUtf8()`. `PackageIndex::search()` scans up to 8 query words on the stack, spills past
  8 words to heap storage, and matches entry fields without concatenating strings.
- **Breaking:** phosphor-mcp: `McpTransport` adds read and write-queue cursors (`m_inputOffset`, `m_queueHead`) to avoid
  per-line buffer shifts. It retains input buffer capacity up to 256 KiB and releases larger buffers after draining.
  This changes the `McpTransport` layout and breaks the ABI. Rebuild code that uses `McpTransport`.
  `McpTool::isValidName()` checks ASCII characters directly without `QRegularExpression`. `McpServer` uses
  zero-allocation blank-line, text-validity, and non-finite pre-scans, stores active request ids in a tagged
  `RequestIdKey`, and caches `resultMeta()`.
- **Breaking:** phosphor-ipc: `IpcRouter` caches per-target `QMetaMethod` tables, coerces call arguments on the stack,
  and tracks dispatch sockets in flat arrays. This changes the `IpcRouter` layout and breaks the ABI. Rebuild code that
  uses `IpcRouter`. `broadcastEvent()` snapshots up to 16 subscribers on the stack, spills to heap storage past 16
  subscribers, and serializes event payloads once per broadcast. `variantToJson()` caches the `QJSValue` metatype and
  reads typed `QVariant` payloads directly. `IpcClient` validates outbound frames directly, rejects payloads deeper than
  1024 nesting levels without parsing JSON, and dispatches replies through flat delivery records.
- **Breaking:** phosphor-scripting: `LuauWatchdog` replaces `std::unordered_map` with Structure-of-Arrays hot and cold
  tables and swap-and-pop removal. It wakes the supervisor thread only when a new deadline is earlier than the current
  wait, which also fixes missed earlier deadlines across multiple engines. This changes the `LuauWatchdog` layout and
  breaks the ABI. Rebuild code that uses `LuauWatchdog`. `Marshal` tracks table cycles in a fixed stack array instead of
  a `QSet` and pre-sizes Luau tables. It reads `QVariant` storage directly and avoids copying `LUA_TSTRING` keys during
  `lua_next`. `Marshal::pushString()` encodes ASCII strings up to 256 bytes on the stack and falls back to
  `QString::toUtf8()` past 256 bytes. `Marshal::getField()`, `Marshal::setField()`, and `LuauEngine` encode NUL-free
  ASCII keys up to 255 bytes on the stack and fall back at 256 bytes. `LuauEngine::guardedPcall()` skips `disarm()` when
  `timeoutMs` is not positive.
- **Breaking:** phosphor-layer: `ScreenSurfaceRegistry<SurfaceT>` replaces its hash map with dense parallel arrays for
  zero-allocation `surfaces()` snapshots and swap-and-pop removal. `syncToScreens()` scans screen lists linearly up to
  32 screens and spills to a `QSet` past 32 screens. This changes the `ScreenSurfaceRegistry<SurfaceT>` layout and
  breaks the ABI. Rebuild code that instantiates `ScreenSurfaceRegistry<SurfaceT>`. `TopologyCoordinator` replaces
  `QMap` with dense sorted parallel arrays for zero-copy `fireSync()` dispatch and deferred tombstone compaction.
  `CompositorLostBroadcaster` splits cookies and callbacks into parallel arrays with swap-and-pop removal and destroys
  removed callbacks outside its mutex. `DefaultScreenProvider` tracks hooked screens in a flat array and packs pending
  flags into a bitmask. `JsonSurfaceStore` checks path segments with `QStringView` instead of `QString::split()`, and
  `Surface` classifies window properties in one pass.
- phosphor-wayland: `BackgroundEffect` tracks blurred windows in a flat lookup table and skips redundant protocol
  updates when the blur region is unchanged. `ForeignToplevel` packs state and dirty flags into 8-bit bitmasks, and
  `ForeignToplevelManager` stores toplevels in dense parallel arrays for zero-allocation `toplevels()` snapshots and
  O(1) removal. `CompositorLost` stores callback cookies and callbacks in parallel arrays with swap-and-pop removal and
  destroys removed callbacks outside the mutex. `ClipboardDevice` and `LayerShellIntegration` remove finished I/O
  contexts and callbacks with swap-and-pop.
- **Breaking:** phosphor-fsloader: `MetadataPackScanStrategy<Payload>` caches sorted `m_sortedPacks` and
  `m_sortedPackIds` snapshots for zero-allocation `packs()` and `packIds()` queries. Its scan sorts and deduplicates
  watch lists in place and formats SHA-1 numeric fields on the stack. `WatchedFileSet` replaces `QHash<QString,
  Fingerprint>` with a dense parallel `QList<Fingerprint>` aligned with `m_paths`. Both changes alter member layouts and
  break the ABI. Rebuild code that uses `MetadataPackScanStrategy` or `WatchedFileSet`. `DirectoryLoader` caches sorted
  entries and removes duplicate hash storage during scans. `SchemaValidator` converts JSON with single-pass UTF-16
  validation and UTF-8 encoding, hinted object insertion, borrowed `QStringView` pointer paths, and `constexpr` keyword
  tables. `resolveWithinDirectory()` uses direct POSIX `realpath()` and `lstat()` stack walks.
  `WatchedDirectorySet::syncFileWatches()` walks path components in a stack buffer for symlink checks, and
  `WatchedDirectorySet::filterNewSearchPaths()` switches from linear search to a set past 64 entries.
- **Breaking:** phosphor-shortcuts: `Registry` replaces `m_entries` with dense Structure-of-Arrays storage, compact flag
  masks, a dirty-index list, and lazily sorted `bindings()` caches. This changes the `Registry` layout and breaks the
  ABI. Rebuild code that uses `Registry`. `PortalBackend` sanitizes session tokens in place without `QRegularExpression`
  and moves pending maps on dispatch. `KGlobalAccelBackend` constructs fixed-width wire key lists in one allocation.
- **Breaking:** phosphor-registry: `Registry<T>` and `PathKeyedOverrides<T>` replace hash-of-value maps with dense
  parallel arrays indexed by key. `Registry<T>` takes zero-allocation snapshots in `forEach()` and compacts in one pass
  in `unregisterByOwner()`. `PathKeyedOverrides<T>::forEachInOrder()` iterates the parallel arrays directly. Both
  changes alter template member layouts and break the ABI. Rebuild code that instantiates `Registry<T>` or
  `PathKeyedOverrides<T>`. `MetadataPackLoader::reconcile()` reuses one `QCryptographicHash` instance per pass.
  `AbiStamp` and `PluginCatalog` validate strings with `QStringView` scanners instead of `QRegularExpression`.
- phosphor-surface: `SurfaceUniformProfile::fill()` copies contiguous std140 arrays with `std::memcpy`.
  `SurfaceShaderRegistry::translateSurfaceParams()` uses static `uTexture<N>` key tables and a `QStringView`
  path-traversal check with a `".."` fast path instead of `QRegularExpression`. `resolveThemeParamColors()`,
  `resolveWindowStateParams()`, `composeStageMap()`, and `chainRoundBottomCorners()` reuse static keys and borrowed
  handles to avoid temporary allocations. `decorationPathIsBaselineIsolated()` and `decorationSurfaceSupported()` match
  subtrees with zero allocations. `DecorationProfileTree::resolve()` and `withSeedDefaults()` walk up to 8 path
  segments on the stack and spill to heap storage past 8 segments.
- **Breaking:** phosphor-pointer: `PointerHistory` replaces its array of padded `Sample` structs with
  Structure-of-Arrays ring buffers, 32-bit flag masks, and cached exponential blend factors. `PointerUniformExtension`
  adds active trail-count tracking to zero only previously populated tail slots. Both changes alter member layouts and
  break the ABI. Rebuild code that uses `PointerHistory` or `PointerUniformExtension`.
  `PointerShaderRegistry::translatePointerParams()` uses static `uTexture<N>` key tables and a `QStringView`
  path-traversal check with a `".."` fast path instead of `QRegularExpression`.
- **Breaking:** phosphor-screens: `ScreenManager` replaces `m_virtualGeometryCache` with a flat Structure-of-Arrays
  topology table for steady-state zero-allocation hit-testing and geometry queries. This changes the `ScreenManager`
  layout and breaks the ABI. Rebuild code that uses `ScreenManager`. `VirtualScreenConfig::rotateRegions()` and
  `VirtualScreenSwapper` use stack buffers up to 16 virtual screens and spill to heap storage past that limit.
  `VirtualScreenConfig::isValid()` tracks indices below 64 in a bitmask, keeps up to 16 larger indices on the stack, and
  spills past 16 to a set. `ScreenIdentity` uses flat contiguous caches with `QStringView` lookup, and
  `PlasmaPanelSource` parses script output with a zero-allocation line scanner instead of `QRegularExpression`.
  `screenInfoListToVariantList()` reuses static keys and pre-reserves each display label buffer.
- **Breaking:** phosphor-audio: `CavaSpectrumProvider` replaces its internal byte buffer and smoothed vector with
  `SpectrumFrameParser`, which changes its layout and breaks the ABI. Rebuild code that uses `CavaSpectrumProvider`.
- **Breaking:** phosphor-config: `IBackend` adds seven virtual single-key read hooks (`readGroupString()`,
  `readGroupInt()`, `readGroupBool()`, `readGroupDouble()`, `readGroupColor()`, `readGroupJson()`, `groupHasKey()`).
  This breaks the ABI. Rebuild each `IBackend` subclass.
- **Breaking:** phosphor-compositor: `DecorationManager` replaces `ICompositorBridge& m_bridge` with `IHost& m_host`.
  Rebuild code that uses it.
- **Breaking:** phosphor-control: `StagingDomain` and `PageController` have new virtual functions (`supportsReset()`,
  `discardPage()`, `coveredPageIds()`). This breaks the ABI. Rebuild each subclass. `discardCurrentPage()` calls
  `discardPage()` of the page, not `discard()`.
- **Breaking:** phosphor-control: `ApplicationController`, `ModuleContext` and `ModuleHost` have new members for page
  toggles, notices, attached domains, omitted pages and the primary module. Their layouts change, so rebuild code that
  uses them.
- phosphor-control: `ApplicationController::resetCurrentPage()` is refused, with a warning, while an async apply or
  discard of all pages is in flight, as `discardAll()` is.
- phosphor-control: `ConfigPageController::dirtyChanged` now fires only on an edge of the value that `isDirty()`
  reports.
- **Breaking:** phosphor-control: `PageRegistry::Entry` has the new member `isHidden`, and `ModulePageMetadata` has the
  new members `group` and `collapsible`. Their layouts change, so rebuild code that uses them.
- **Breaking:** phosphor-registry: `PluginCatalog` refuses a plugin before it loads it when its metadata has no valid
  `"Abi"` stamp, or when the stamp names a repository that the process has loaded at another major.minor version. Build
  each seam plugin with `phosphor_install_seam_plugin()` or `phosphor_stamp_seam_plugin()`.
- phosphor-registry: `PluginCatalog` gives the right reason for a plugin whose metadata the running Qt cannot read,
  such as one from a newer Qt with a newer metadata format. The reason names the Qt version and the format of the
  plugin. A plugin with damaged metadata in a format that this Qt knows gets a reason of its own. Before, the
  catalog called both "not a Qt plugin".
- **Breaking:** `phosphor_install_targets()` stops the configure when the `project()` of the calling directory has no
  plain name or no `VERSION`, because the ABI stamp needs both. It also adds a generated source, the ELF note, to each
  shared library that it installs.
- **Breaking:** `org.phosphor.control` and `org.phosphor.surface` register the classes of their libraries as foreign
  types. The QML modules no longer compile a second copy of `PhosphorControl` and `SurfaceShaderItem`, so a program and
  the QML engine use one copy of each class. The public headers of `PhosphorControl` and `SurfaceShaderItem` no longer
  have `QML_ELEMENT`, `QML_NAMED_ELEMENT` or `QML_UNCREATABLE`.
- **Breaking:** `PHOSPHOR_CONTROL_QML_INSTALL` and `PHOSPHOR_SURFACE_QUICK_QML_INSTALL` are `ON` by default, as
  `PHOSPHOR_ANIMATION_QML_INSTALL` is. An app that embeds the libraries installs a SHARED module only when it names it.
- **Breaking:** The developer install of a SHARED QML module puts the backing library in the libdir, not beside the
  plugin in Qt's QML directory.
- **Breaking:** The libraries need Qt 6.11 or newer. The configure stops with an error on Qt 6.10. `QT_MIN_VERSION` is
  6.11.0, and each installed CMake package config asks for Qt 6.11.
- **Breaking:** `PhosphorRendering::ShaderEffect` has no member for the screen connection of Qt 6.10 now, so its layout
  changes. Rebuild code that uses it.
- phosphor-shaders: `CustomParams::slotKey()`, `CustomParams::glslAccessor()`, `CustomColors::colorKey()`,
  `CustomColors::glslAccessor()`, and `ShaderRegistry::ParameterInfo::uniformName()` use static `QStringLiteral`
  lookup tables for zero-allocation queries. `buildParamPreamble()` assigns slots with fixed bitmasks instead of `QSet`.
  `versionDirectiveEnd()`, `kwinGlesDialect()`, `kwinDesktopDialect()`, `ShaderIncludeResolver`, and
  `ShaderEntryPoint.h` helpers scan `QStringView` slices without per-line `QStringList` splits or regex passes.
  `ShaderRegistry` reads cached `ShaderPack` entries by reference.
- **Breaking:** phosphor-rendering: change the object layout (ABI) of `ShaderPass`, `ShaderNodeRhi` (and subclasses
  such as `ZoneShaderNodeRhi`), and `ZoneUniformExtension`. Rebuild code that uses them. `ShaderPass` replaces its
  `std::map` extra-binding table with a 32-slot bitmask array and keeps a reusable RGBA8 audio-upload staging image.
  `ZoneUniformExtension` tracks its active zone count, clears vacated tail slots in contiguous blocks, and omits dirty
  marks when zone values stay unchanged. `ShaderEffect::setShaderParams()` decodes parameter, color, and texture keys in
  one allocation-free pass. Steady-state `setAudioSpectrum()` and `setBufferShaderPaths()` calls perform zero heap
  allocations.
- **Breaking:** phosphor-rules: `ResolvedActions` moves to `CompiledRuleTable.h`, which `RuleEvaluator.h` includes, and
  keeps its slots in a flat list. The layouts of `ResolvedActions`, `RuleEvaluator`, `RuleSet` and `WindowQuery`
  change. Rebuild code that uses them.
- **Breaking:** phosphor-layer: `ILayerShellTransport` has the new virtual functions `createWindow()` and
  `providesWindows()`. This breaks the ABI. Rebuild each subclass.

### Removed

- **Breaking:** phosphor-compositor (0.2.0): remove the legacy `DaemonClient`, `ICompositorBridge`, `IDragHandler`,
  `IGeometryHandler`, `ILifecycleHandler`, `FloatingCache`, and `ZoneCache` types, and remove the `ICompositorBridge`
  overloads from `DecorationManager` and `SnapAssistFilter`. Compositor hosts use `IHost` and `IPlacementTransport`
  instead.

### Fixed

- phosphor-control: a control module plugin with translated metadata larger than 256 KiB now builds with GCC and
  Clang. Before, the build stopped in qplugin.h. `phosphor_add_control_module_metadata()` raises the constexpr limits
  of the compilers on the plugin, so metadata of up to 4 MiB builds.
- A clean (`cmake --build --clean-first` or the `clean` target) no longer deletes the source of the ELF note that
  `phosphor_install_targets()` writes at configure time. Before, the next build stopped because the file was missing.
- phosphor-compositor: `ScrollDecisions::mayCarryCommittedSize` carries a committed size that is larger than its
  column by `CommittedSizeTolerancePx` or less. Before, it refused that size, and the column was offered again on
  every batch. A window that keeps an aspect ratio, such as a Firefox Picture-in-Picture window, then went to the top
  of its column and back to the center at each batch.
- phosphor-wayland: a session lock surface does not commit before it acknowledges its first configure, which
  `ext-session-lock-v1` forbids. Before, Qt committed the new surface at once, and the compositor could end the client
  with a protocol error. The fix needs a Qt that has `QWaylandShellSurface::commitSurfaceRole()`.
- phosphor-dbus: two or more `ObjectManager` instances that watch the same service on one connection no longer abort
  the process. Before, each observer read the same `InterfacesAdded` or `InterfacesRemoved` argument, and libdbus
  aborted at the second read. The instances now share one decode of each signal.

## [0.3.2] - 2026-12-13

### Added

- phosphor-paths: `applyQmlRuntimeFixes()`. Below Qt 6.12.2 it sets `QV4_GC_TIMELIMIT` to 0, unless the user set it
  to a number. The incremental garbage collector of these Qt versions can destroy the JavaScript wrapper of a live
  object (QTBUG-152364). The functions and declared properties of the object then read as undefined.
  It adds two exported functions, so the API and the ABI grow, and nothing breaks.
- phosphor-protocol: the window metadata key `WindowMetadataKey::WindowTag` (`windowTag`), the tag that an app gives
  a toplevel through the xdg-toplevel-tag-v1 protocol. It is a new constant in a header only, so the API grows and
  the ABI does not change.

### Changed

- phosphor-config: a flush of `JsonBackend` measures the changes of the backend against the document of its last load
  or flush. A caller that writes the document with `writeJsonAtomically()` after `replaceRoot()` must reload after it.
  Before, such a caller called `clearDirty()`. A call of `clearDirty()` after `replaceRoot()` still puts the flag back
  for a caller that restores a snapshot of the document.

### Fixed

- phosphor-config: a flush of `JsonBackend` (`sync()`, `commit()` or the write at destruction) writes only the changes
  of the backend over the file as it is then. Before, it wrote its whole document, which put back the old value of each
  key that another process had changed since the backend read the file. This happened, for example, when a discarded
  edit left the backend dirty and the backend wrote at destruction. A flush over a file that another process migrated
  to another schema version is refused. When the backend has no unsaved edit, `applyMigration()` starts from the file
  as it is when it runs. It refuses to migrate while a `JsonGroup` view is open.
- phosphor-config: `JsonBackend` does not write its file at a sync or at destruction when an undone edit leaves the
  document as it was. A discarded staged edit is an example. The backend still writes when the file does not hold
  every change of the backend yet.

## [0.3.1] - 2026-12-10

### Changed

- The log and error messages use American spelling, for example "engine not initialized" in phosphor-scripting and
  "initializing" in phosphor-shortcuts. Code that compares these messages must use the new text.
- More log and error messages use American spelling, for example "unrecognized fboExtent" in phosphor-animation and
  "SVG rasterize size" in phosphor-rendering.
- Each pin of a phosphor-works repository names its archive under `PHOSPHOR_FORGE`, which is
  `https://github.com/phosphorworks` by default. `-DPHOSPHOR_FORGE=<url>` fetches the archives from another address
  that serves the same archives, and the fetch script passes it on to the pinned trees.
- The test suite reads the packs of phosphor-shader-packs 0.2.0.

## [0.3.0] - 2026-12-07

### Added

- `phosphor_check_test_isolation()` in `cmake/PhosphorTestIsolation.cmake`. Call it last in the root CMakeLists.txt.
  It stops the configure when a test of the project has no XDG sandbox, no HOME of its own or, where the test is a
  target, no private-bus launcher. `EXCLUDE` names the tests that are not Qt programs.
- `phosphor_gtest_discover_tests()` in `cmake/PhosphorTestIsolation.cmake`. It calls `gtest_discover_tests()` and gives
  each discovered test the private-bus launcher, an XDG sandbox and a HOME of its own. `phosphor_check_test_isolation()`
  now also stops the configure on tests that a plain `gtest_discover_tests()` adds.
- `phosphor_apply_command_test_isolation()` in `cmake/PhosphorTestIsolation.cmake`. It gives the XDG sandbox and a HOME
  to a test whose command is a script or a program that the test does not name as a target.
- phosphor-surfaces: `SurfaceManagerConfig::shareGraphicsDevice`. With the basic render loop, every window of the manager
  renders through one QRhi that the manager creates, in place of a QRhi and its device memory pools for each window.
  `SurfaceManager::sharedRhi()` returns it. Each window keeps a reference, so the QRhi outlives the manager while a
  window still uses it. The pipeline cache at `pipelineCachePath` seeds and saves the shared QRhi.
- phosphor-layer: `SurfaceConfig::releaseSwapchainOnHide`. When it is set, `Surface::hide()` destroys the platform
  window after the unmap, and the scene graph then releases the swapchain with its GPU memory. Qt keeps the swapchain
  of a hidden window. The QQuickWindow and its QML scene stay, and the next `show()` makes a new platform window and
  swapchain.
- phosphor-rules: registered match fields. `FieldRegistry` (`FieldRegistry.h`) takes a `FieldDefinition` from a
  consumer: the id (at or above `FirstRegisteredField`), the wire string, the value kind, the source (window or
  context), the operators, a default value and editor hints. A leaf on a registered field loads, evaluates and is
  written like a leaf on a built-in field. `WindowQuery::registeredValues` carries the value of a registered field by
  its id. `allFields()`, `operatorsFor()`, `fieldType()` and `fieldIsKnown()` answer for both kinds of field.
- phosphor-rules: a leaf on a field that the process did not register is kept as an opaque leaf, with a warning, and
  written back unchanged. An expression that holds one never matches. Before, the loader dropped the whole match,
  so a process without a vocabulary deleted those rules from `rules.json` at its next save.
- phosphor-packages: package indexes. `AppProfile::indexes` names reviewed `index.json` files, each with a name and a
  copy for offline use. A package that one index lists installs by its ID, and `NAME/ID` chooses an index. A
  dependency in the short form `"id": "^0.3"` resolves through the index of the package that requires it. Only the
  versions that an index lists install, with files that match its pins. The lock file records the index of each
  package, so an update stays on it, and a move to another index needs a replace. `PackageIndex::search()` finds
  packages by words.
- phosphor-packages: a new library that installs the script packages of an app. It reads the installer fields of
  `package.json`, version ranges, the SHA-256 tree hash of a package, the lock file `packages.lock.json`, and the
  store of installed packages with a link to the version in use. The app passes its name, its API version, its
  permission names, the suffixes of its code files and its directories. A package holds no executable file, native
  binary or WASM module.
- phosphor-packages: the fetchers of Git sources (`gh:OWNER/REPOSITORY`, `git+https://`, `git+file://`), whose
  versions are tags `vX.Y.Z`, and of tar and zip archives over HTTPS or from a file. Git runs with no work tree, no
  configuration of the user, no credentials and only the `https` and `file` transports. libarchive unpacks with its
  built-in filters. A link, a device or a path that leaves the package is never written.
- `PHOSPHOR_LIBS_PACKAGES` builds phosphor-packages, which needs libarchive 3.6. It is on at the top level and off
  as a subproject: an app that installs packages turns it on before it adds the tree.
- phosphor-packages: the resolver and the installer. The resolver chooses one version and one source for each ID, in
  every range that asks for it, and keeps an installed version while it fits. A dependency must be a library, and a
  package from the network cannot name a local file. The installer adds, updates, removes, rolls back, syncs from the
  lock file with no network when the store holds every version, and verifies. Each operation is a plan that the app
  shows before it applies it. Another source for an installed ID needs an explicit replace.
- phosphor-control: an app can build a control module into itself. `phosphor_add_control_module_metadata(RESOURCE
  <path>)` puts the generated metadata, with its translations, into the target as a Qt resource, for
  `ModuleMetadata::parse()`.
- phosphor-control: `phosphor_add_control_module_metadata(UNFINISHED)` (the tool option `--unfinished`) also adds
  each unfinished translation that is not empty, as `lrelease` ships it by default.
- phosphor-control: a module can list search entries for the rows of a section that it adds to the page of another
  module. An extension lists the anchors of its rows in `Anchors`, and a `Search` entry names the `Extension` in place
  of a `Page`. `ModuleHost` indexes each row on the target page, at `<module>:<anchor>`, while the extension is
  active.
- phosphor-pointer: each press and each release has a seed, a random value in [0, 1) that `PointerHistory` draws one
  time for the event with `drawLegSeed()`. `PointerFrameState::pressSeed` and `releaseSeed` hold them, and
  `PointerUniformExtension` writes them to `uPointerFlags.z` and `.w`, which were reserved. A pack that adds the seed
  to its hash shows a new pattern for each click, also at the same pixel. `PointerHistory::setSeedGenerator()` gives
  a host that renders references the same seeds on each run.
- phosphor-rules: `EvaluatorScope` describes one evaluator of a consumer as data: the terminal types that it honors
  and the actions that it resolves, by domain and by tag. `ActionRegistry::registerEvaluatorScope()`,
  `evaluatorScope()`, `evaluatorScopes()` and `scopeResolves()` hold and read the scopes, and
  `RuleEvaluator::useEvaluatorScope()` takes a scope.

### Changed

- `phosphor_apply_test_isolation()` sets `HOME` to a folder for each test in the build tree, `test-home/<test>`.
  `QStandardPaths::setTestModeEnabled(true)` ignores `XDG_*_HOME` and writes to `$HOME/.qttest`, so before, every test
  in test mode wrote into the user's real `~/.qttest`.
- phosphor-animation: the SurfaceAnimator makes the ShaderEffectSource that captures a shader anchor, and the
  HoverHandler that gives `iMouse`, from QML in the engine of the anchor. They are no longer made through the private
  Qt Quick classes. A shader leg on an anchor that no QML engine owns runs without capture and hover, and logs a
  warning.
- phosphor-wayland: `BackgroundEffect` finds the Wayland integration without the private `QGuiApplicationPrivate`.
- phosphor-shaders, phosphor-animation, phosphor-pointer, phosphor-surface: the shader contract uses generic names,
  with no prefix of an app. The generated `main()` writes through `PHOSPHOR_FINALIZE_COLOR`.
  `kwinTopDownTexcoordsDefine()` defines `PHOSPHOR_OFFSCREEN_TEXCOORDS_TOP_DOWN`, and the compositor vertex stages test
  it. `lineDirective()` names its macros `PHOSPHOR_LINE_<string>_<line>`. The old names are gone, so the packs must be
  at a commit that uses the new names.
- phosphor-rules (0.2.0): the library ships no action vocabulary. `ActionRegistry::instance()` starts empty, and the
  library or app that owns an action registers its descriptor at the composition root of each process. The action
  vocabulary moved to `phosphor-engine-rules` in phosphor-engine-libs, with the same wire strings.
- phosphor-rules: `Rule::fromJson()` keeps an action of an unregistered type as it is, with a warning, and
  `Rule::toJson()` writes it back unchanged. No evaluator resolves it. Before, the loader dropped it, so a process
  that registered only part of the vocabulary deleted the rest from `rules.json` at its next save.
- phosphor-rules: `Rule::validationIssues()` finds a terminal action that cancels a co-located action from the
  registered evaluator scopes, not from a list of action types.

- phosphor-shaders: `drawLegSeed()` moves from phosphor-animation to `<PhosphorShaders/BaseUniforms.h>`, beside
  `clampLegSeed()` and the `iLegSeed` member that it fills. A host that does not link phosphor-animation can now
  draw a seed, for a leg or for an event that it gives with its age. `AnimationShaderContract::drawLegSeed` names
  the same function, so the code that calls it does not change.
- phosphor-registry: the interface id of a bar widget plugin (`PhosphorRegistryBarWidgetPlugin_iid`) is
  `org.phosphor_works.BarWidget/1`. A plugin that has the macro in its `Q_PLUGIN_METADATA` only needs a rebuild.
- The JSON schemas in `data/schemas/` have the id `urn:phosphor-works:schema:<name>` and a title with no app name.
- No library, test, document or comment names an app of the suite. `tools/check-app-names.py`, which the CI runs,
  fails on an app name. The release history of this file is the only exception.
- **Breaking:** phosphor-surface: the decoration surface paths are a table that each host fills at startup.
  `<PhosphorSurface/DecorationSurfaceRegistry.h>` replaces `DecorationSupportedPaths.h`. A host calls
  `registerDecorationSurfaces()` with a `DecorationSurface` row for each surface that it draws or stores, before it
  parses or resolves a `DecorationProfileTree`. A row can isolate its subtree from the baseline
  (`baselineIsolated`), and a process that stores the tree for another process can keep every path below a family
  (`openSubtree`). The library holds only the `shell` root and `pointer`. The accessors of the window, OSD, popup
  and shell leaves and `decorationLeafSurfacePaths()` are removed. The hosts that draw those surfaces hold them.

### Removed

- phosphor-animation (0.2.0, breaking): the C++ class `PhosphorMotionAnimation` and its header
  `PhosphorMotionAnimation.h`. `PhosphorMotionAnimation` is now a QML component of `org.phosphor.animation`: a
  `PropertyAnimation` whose `duration` and `easing` bind to the new `PhosphorMotionResolver`
  (`PhosphorMotionResolver.h`). QML code that sets `profile` and `durationOverride` does not change. A registry
  edit applies at the next start of the animation, as before. PhosphorAnimation no longer links `Qt6::QuickPrivate`,
  and no library includes a private Qt Quick header, so a Qt minor update does not break the build.
- phosphor-rules (0.3.0, breaking): the placement match fields `Mode`, `Zone`, `IsSnapped`, `IsTiled`,
  `IsFloating`, `TiledWindowCount` and `ActiveLayout`, their `WindowQuery` members, and `ModeToken` and
  `kModeTokens`. phosphor-engine-rules registers them with the same wire strings. The built-in fields after them have
  new numbers, `FieldCount` is now `BuiltinFieldCount`, and the classifier functions are no longer inline.
- phosphor-rules: `ActionTypes.h`, `ActionParams.h`, `ActionSlots.h`, `ContextRuleBridge.h`, `ExclusionRules.h`, the
  `Tag` constants and `ruleHasLiveEffectAction()` are removed. They are in `phosphor-engine-rules` in
  phosphor-engine-libs now.
- phosphor-compositor: `BorderState` and the `TilingStateHelpers` functions over it (`isTiledWindow`,
  `screenForTiledWindow`, `addTiledOnScreen`, `removeTiledOnScreen`, `removeFromOtherScreens`, `removeFromAllScreens`
  and `tiledOnScreen`) are removed. `cleanupClosedWindowState()` takes no `BorderState`. A plugin keeps the record of
  which windows a placement mode holds itself.
- **Breaking:** phosphor-protocol: the snap-assist card sizing (`SnapAssistCardScaleBase`, `SnapAssistIconSizeRatio`,
  `SnapAssistMinIconLogicalPx`, `SnapAssistThumbnailHeadroom` and `snapAssistThumbnailBoxPx()`) is removed from
  `ServiceConstants.h`. It is how a client draws its card, not a part of the D-Bus contract. The constants that
  both ends of the wire must agree on stay.

### Fixed

- phosphor-surfaces: a window that renders through the shared QRhi of `shareGraphicsDevice` now presents every frame
  that it renders. After an expose, the basic render loop rendered one frame without presenting it, which left a
  swapchain image acquired while other windows moved the frame slot of the shared QRhi on. The next frames then
  presented images that they had not acquired (Vulkan validation errors under fast show and hide), and a driver
  with no free image could block. The first update request after an expose now waits one frame for an update that
  presents.
- phosphor-layer: the documentation of `releaseSwapchainOnHide` says that Qt 6.12 leaks the command buffers of each
  destroyed Vulkan swapchain ([QTBUG-153065](https://qt-project.atlassian.net/browse/QTBUG-153065)), so the option
  suits a surface that hides rarely until the minimum Qt version has the fix.
- phosphor-layer: with `releaseSwapchainOnHide`, `Surface::hide()` now destroys the platform window from the event loop,
  not at once. A hide that ran inside a callback of that platform window, for example from `frameSwapped` during an
  expose with the basic render loop, destroyed the window under its own call stack, and the process crashed. A
  `show()` before the event loop runs keeps the platform window.
- phosphor-control: `AboutPageShell` no longer logs "Cannot specify left, right, and horizontalCenter anchors" when
  the page opens. Kirigami.ScrollablePage anchors the left and right edges of the content column, so the column has
  no horizontal anchors of its own. The layout does not change.

## [0.2.0] - 2026-12-03

### Added

- The developer install exports the STATIC QML modules `org.phosphor.animation`, `org.phosphor.surface`,
  `org.phosphor.control` and `Phosphor.Ipc`: each backing library and its plugin, with Qt's object libraries, in the
  export set of its package, and the qmldir, type info and QML files in `<libdir>/phosphor-libs/qml`. A program that
  links an installed phosphor-libs links `PhosphorAnimation::PhosphorAnimationQml` and `PhosphorAnimationQmlplugin`
  as a program that adds the tree does. `qt_import_qml_plugins()` links the plugins too, with
  `<Package>_STATIC_QML_IMPORT_PATH` in the program's `QT_QML_IMPORT_PATH`. `phosphor_install_static_qml_module()` in
  `cmake/PhosphorSuite.cmake` makes the install rules, and the test `phosphor_libs_static_qml_install` builds a
  program against an install of the build.
- phosphor-paths: `appPackagesSubdir()`, `appPackagesDir()` and `appPackagesLockFile()` name the package library
  of an app (`phosphor-works/<app>/packages` in the data roots) and the lock file of its installed packages
  (`packages.lock.json` beside its config). ([workspace#121](https://git.phosphor-works.org/phosphor-works-archive/workspace/issues/121))
- phosphor-rules: the window action `keepPlacement` (slot `keep-placement`, a bool `value`, tag `EffectVerdict`). A
  rule with value true keeps a matched window in the rect that its engine placed it in: the zone, the tile or the
  column. The compositor reads it in every engine mode.
- phosphor-animation, phosphor-rendering and phosphor-shaders: `iLegSeed`, a per-leg random value in [0, 1) in the
  animation uniform contract. It is the float at std140 offset 664 of `BaseUniforms`, in the pad after `iIsReversed`,
  so the block stays 672 bytes. `SurfaceAnimator` draws a fresh value for each leg, also when it reuses a parked
  shader item. `ShaderEffect` has a `legSeed` property that holds the value in [0, 1).
  `AnimationShaderContract::drawLegSeed()` gives a host the same generator and range, and
  `PhosphorShaders::clampLegSeed()` holds the range for every writer. A leg that continues the visible motion of the
  leg before it, such as a retarget, keeps that leg's value. A pack that offsets a hash by the value gets a new
  pattern on each play and a stable pattern during the play.
  ([workspace#115](https://git.phosphor-works.org/phosphor-works-archive/workspace/issues/115))
- phosphor-control: `ConfigPageController`, one generic page controller for a page whose settings are data: a list of
  `ConfigEntry` (anchor, group, key, section) over a `ConfigValueSource`. QML binds each setting by its anchor through
  the `values` map, and reads its type, default, range, choices and description from `meta(anchor)`. The staging
  (dirty, apply, discard, reset of the page or of one section) is generic over the keys.
  ([workspace#58](https://git.phosphor-works.org/phosphor-works-archive/workspace/issues/58))
- phosphor-config: `RangeValidator`, a validator that tells its range. `KeyDef::range()` and `Schema::rangeFor()`
  read the range of a key back as data. `clampDouble`, `clampInt` and `clampIntOrDefault` make the usual range
  validators. ([workspace#58](https://git.phosphor-works.org/phosphor-works-archive/workspace/issues/58))
- phosphor-ipc: `PhosphorIpcCli::runCommand()` and `isCommand()` run one generic subcommand in a program that has
  its own command line and `QCoreApplication`, such as `afterglow ctl`.
- phosphor-ipc: `PhosphorIpcCli`, the command-line client of a socket (`call`, `list`, `schema`, `subscribe`) as a
  library. An app's program, such as `lambentctl`, calls `PhosphorIpcCli::run()` with `programForApp()`. It came
  from Lambent's `phosphorctl`. Its exit codes are those of `afterglow ctl`: 0 for success, 1 for an error, 2 for a
  usage error. (phosphor-works-archive/workspace#76)
- phosphor-ipc: `IpcRouter::displayName()` and `displaySocketPath(appName)` give the socket of an app with one
  instance on each Wayland display, `$XDG_RUNTIME_DIR/<app>-<display>.sock`, by Afterglow's rule for its sockets.
- phosphor-ipc: `IpcRouter::defaultSocketPath(appName)`, `socketEnvironmentVariable(appName)` and
  `socketPathForApp(appName)` give each app its own socket, `$XDG_RUNTIME_DIR/<app>.sock`, which the variable
  `<APP>_SOCKET` overrides. (phosphor-works-archive/workspace#76)
- phosphor-ipc: the router closes a connection from a process of another user at accept, with a warning, and emits
  `connectionRefused()`. (phosphor-works-archive/workspace#36)
- An app can embed the libraries: with `PHOSPHOR_EMBED_APP` set to its name before it adds the tree, and its programs
  and plugins named with `phosphor_install_embedded(FOR ...)`, the install holds only the shared libraries that those
  link, with the Qt plugins, license notices and user data of their directories, in `<libdir>/phosphor-works/<app>`,
  `share/licenses/<app>` and `share/phosphor-works/<app>`, with `$ORIGIN` run paths. `phosphor_embedded_dirs()` gives the app both directories, and
  `PhosphorWayland::registerLayerShellPlugin()` finds the plugin beside the libraries. Without it the install is the
  developer install, as before. Every library installs through `phosphor_install_targets`, `phosphor_install_devel`,
  `phosphor_install_qt_plugin` and `phosphor_install_notice` in `cmake/PhosphorSuite.cmake`, which PhosphorPaths'
  CMake package now installs.
- `phosphor-scripting` installs Lua's MIT notice (`LICENSE.Lua`) beside Luau's: Luau derives from Lua and carries it.
- `PHOSPHOR_LIBS_QT=OFF` configures the tree without Qt and builds only `phosphor-channel`, for a program with no Qt.
- `phosphor-wayland` installs the license notices of the Wayland protocols it compiles in, as
  `share/licenses/phosphor-libs/LICENSE.wayland-protocols`: each protocol's notice under its name and SPDX identifier
  (MIT or HPND-sell-variant), read from the vendored XML at configure time. A protocol with no notice, or with another
  license, stops the configure. (phosphor-works-archive/PlasmaZones#1193)

### Removed

- `cmake/PhosphorLibTesting.cmake` (`phosphor_lib_enable_tests()`). Each library gates its tests on
  `PHOSPHOR_LIBS_TESTS`.
- `PHOSPHOR_LIBS_BUNDLED_PACKS_DIR` and the animation and pointer test cases that read an app's bundled packs.
  PlasmaZones checks its packs against the library constants in its own tests.
- `PhosphorProtocol::Service::Apps`, the single-instance identities of PlasmaZones' settings app (Facet) and layout
  editor. They belong to those programs: PlasmaZones keeps them as `PlasmaZones::AppIdentity`.

### Changed

- **Breaking:** phosphor-ipc has no default socket. `IpcRouter::start()` needs a path and fails with an empty one,
  and `IpcRouter::defaultSocketPath()` takes the app name. The name `phosphor.sock` belongs to the Phosphor compositor.
  (phosphor-works-archive/workspace#76)
- The libraries' tests build only in this repository's own build, or in a library configured on its own. An app or
  the workspace superbuild that adds the tree with `BUILD_TESTING` on no longer builds them.
- `PhosphorWayland::ClipboardDevice` uses `ext-data-control-v1` when the compositor has it, and the older
  `wlr-data-control-unstable-v1` only when it does not. KWin advertises only the ext protocol, so clipboard history
  now works there.

### Fixed

- phosphor-animation: `AnimatedValue::retarget()` starts the new segment at the last tick, so the next `advance()`
  moves the value. Before, `retarget()` reset the start time, and that `advance()` only latched it. A value that a
  caller retargets each frame, such as a scroll under a mouse wheel, did not move until the retargets stopped.
  After no tick for more than 100 ms, the new segment starts at the retarget.
- The phosphor-screens libraries use CMake's own run path in the build tree, not their installed `$ORIGIN` one, so
  their tests and the tests that load them also run in an app whose libraries build in separate directories.

## [0.1.0] - 2026-11-26

The first release. It has 32 libraries: `phosphor-animation`, `phosphor-audio`, `phosphor-channel`, `phosphor-compositor`, `phosphor-config`, `phosphor-control`, `phosphor-dbus`, `phosphor-fsloader`, `phosphor-geometry`, `phosphor-identity`, `phosphor-ipc`, `phosphor-layer`, `phosphor-layout-api`, `phosphor-mcp-ipc`, `phosphor-mcp`, `phosphor-overlay`, `phosphor-paths`, `phosphor-pointer`, `phosphor-protocol`, `phosphor-registry`, `phosphor-rendering`, `phosphor-rules`, `phosphor-screens`, `phosphor-scripting`, `phosphor-service-idle`, `phosphor-shaders`, `phosphor-shell-patterns`, `phosphor-shortcuts`, `phosphor-surface-quick`, `phosphor-surface`, `phosphor-surfaces`, `phosphor-wayland`. The tag `v0.1.0` is commit `5f7ce79f`, which PlasmaZones, Lambent and Afterglow pin.

[Unreleased]: https://github.com/phosphorworks/phosphor-libs/compare/v0.4.0...HEAD
[0.4.0]: https://github.com/phosphorworks/phosphor-libs/compare/v0.3.2...v0.4.0
[0.3.2]: https://github.com/phosphorworks/phosphor-libs/compare/v0.3.1...v0.3.2
[0.3.1]: https://github.com/phosphorworks/phosphor-libs/compare/v0.3.0...v0.3.1
[0.3.0]: https://git.phosphor-works.org/phosphor-works-archive/phosphor-libs/compare/v0.2.0...v0.3.0
[0.2.0]: https://git.phosphor-works.org/phosphor-works-archive/phosphor-libs/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/phosphorworks/phosphor-libs/releases/tag/v0.1.0
