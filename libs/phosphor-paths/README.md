<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-paths

phosphor-paths names the folders where every Phosphor app keeps its files. It also moves a tree that an app kept in an
earlier place into its new place, one time. It loads the translation catalogs of an app from beside its program. It also applies the settings of the Qt runtime that
every app needs before its first QML engine.

## Responsibility

Each XDG root holds one folder for the whole suite, `phosphor-works`:

- **Shared trees** are directly below it, for the data that more than one app reads: `phosphor-works/layouts`,
  `phosphor-works/curves`, `phosphor-works/translations`, and every shader family under
  `phosphor-works/shaders/<family>`.
- **The files of one app** are in the folder of that app, `phosphor-works/<app>`. Its config is in the config root.
  Its state and cache are in their roots. The data that only it reads is in the data roots.

This library names those places, so no app or library spells the suite folder itself.

Every app calls it at the top of `main()`, so it also holds the settings of the Qt runtime that each app applies there
(`applyQmlRuntimeFixes`).

It depends on Qt6::Core only.

## Key types

| Function | Header | Purpose |
|----------|--------|---------|
| `suiteDirectoryName()` | `SuiteDirectories.h` | `phosphor-works` |
| `commonDataSubdir(tree)` | `SuiteDirectories.h` | A shared tree relative to the data roots, `phosphor-works/<tree>` |
| `setAppDirectoryName(name)`, `appDirectoryName()` | `SuiteDirectories.h` | The folder name of the app. Set it one time at the top of `main()`. The process aborts if the name is read before it is set, or if `isValidDirectoryName()` refuses the name |
| `appSubdir()` | `SuiteDirectories.h` | `phosphor-works/<app>`, relative to any XDG root |
| `appConfigDir()`, `appDataDir()`, `appStateDir()`, `appCacheDir()` | `SuiteDirectories.h` | The writable config, data, state and cache directories of the app |
| `appDataSubdirFor(app)`, `appStateDirFor(app)`, `appConfigDirFor(app)` | `SuiteDirectories.h` | The data folder of another app relative to the data roots, and its writable state and config directories. Empty if `isValidDirectoryName()` refuses the name |
| `appPackagesSubdir()`, `appPackagesDir()` | `SuiteDirectories.h` | The package library of the app: `phosphor-works/<app>/packages` relative to the data roots, and its writable directory |
| `appPackagesLockFile()` | `SuiteDirectories.h` | `packages.lock.json` beside the config of the app, which the package installer writes |
| `appTranslationDirs()`, `commonTranslationDirs()` | `Translations.h` | The directories of the app's own Qt translation catalogs (installed in `share/phosphor-works/<app>/translations`, or in a build tree) and of the suite's shared ones (`share/phosphor-works/translations`), relative to the program's directory. The shared ones are also in each XDG data root |
| `installTranslationCatalog(app, name, dirs)` | `Translations.h` | Installs the catalog `<name>_<locale>.qm` of the current locale from the first directory that has it, as a child of the application object |
| `loadTranslations(app, appCatalogs, commonCatalogs)` | `Translations.h` | Installs the app's catalogs, then the shared ones. Call it for each application object |
| `applyQmlRuntimeFixes()` | `QmlRuntime.h` | Turns off the incremental garbage collector of the QML engine below Qt 6.12.2 (QTBUG-152364), unless the user set `QV4_GC_TIMELIMIT`. Call it in `main()` before the first QML engine |
| `moveTreeContents(from, to, last)` | `TreeMove.h` | Moves the files of a tree into a new place, and keeps the files that are already there. The optional file `last` moves only after all others did |

## Use

```cpp
#include <PhosphorPaths/QmlRuntime.h>
#include <PhosphorPaths/SuiteDirectories.h>
#include <PhosphorPaths/TreeMove.h>

int main(int argc, char** argv)
{
    PhosphorPaths::setAppDirectoryName(QStringLiteral("myapp"));
    // Before the first QML engine.
    PhosphorPaths::applyQmlRuntimeFixes();
    QCoreApplication app(argc, argv);

    // ~/.config/phosphor-works/myapp/config.json
    const QString config = PhosphorPaths::appConfigDir() + QStringLiteral("/config.json");
    // phosphor-works/shaders/surface in every XDG data root
    const QStringList packs = QStandardPaths::locateAll(QStandardPaths::GenericDataLocation,
        PhosphorPaths::commonDataSubdir(QStringLiteral("shaders/surface")), QStandardPaths::LocateDirectory);
}
```

The app's catalogs (`myapp_de.qm`) load from beside the program. The shared catalog of a component library
(`components_de.qm`) loads from there too, or else from `phosphor-works/translations` in an XDG data root. Qt asks the catalog installed last first:

```cpp
#include <PhosphorPaths/Translations.h>

PhosphorPaths::loadTranslations(&app, {QStringLiteral("myapp")}, {QStringLiteral("components")});
```

An app that kept its files in `<root>/myapp` before moves them one time, if the new config is not there yet.

```cpp
if (!QFileInfo::exists(config)) {
    const QString root = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    PhosphorPaths::moveTreeContents(root + QStringLiteral("/myapp"), PhosphorPaths::appConfigDir());
}
```

## In CMake

Install destinations use the same name, never a literal: `PHOSPHOR_SUITE_DIRECTORY_NAME`. The phosphor-libs tree
defines it one time, in `cmake/PhosphorSuite.cmake`. That file has no dependency, so a build without Qt can include
it too. `find_package(PhosphorPaths)` sets the name for an installed copy.

```cmake
include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")
install(DIRECTORY data/layouts/ DESTINATION ${KDE_INSTALL_DATADIR}/${PHOSPHOR_SUITE_DIRECTORY_NAME}/layouts)
```

## Dependencies

- Qt6::Core
