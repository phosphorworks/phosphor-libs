// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorPaths/phosphorpaths_export.h>

#include <QString>
#include <QStringList>

class QCoreApplication;

namespace PhosphorPaths {

// Where an app finds the Qt translation catalogs (`<name>_<locale>.qm`) of
// its own and of the suite. The directories beside the program come first. They
// are relative to the program's directory, so an install in any prefix and a
// build tree both work.

/// The directories of the app's own catalogs, highest priority first:
///   1. `<program dir>/../share/phosphor-works/<app>/translations` (installed)
///   2. `<program dir>/..` (a build tree, where qt_add_lrelease writes them)
///   3. `<program dir>/../translations` (a build tree, lrelease run by hand)
/// Needs setAppDirectoryName() and a QCoreApplication.
PHOSPHORPATHS_EXPORT QStringList appTranslationDirs();

/// The directories of the catalogs that every app of the suite shares, such as
/// that of a shared QML component library, highest priority first:
///   1. `<program dir>/../share/phosphor-works/translations`
///   2. `phosphor-works/translations` in each XDG data root, the writable one
///      first. The package of another app can own the shared catalogs, and it
///      can have a prefix of its own.
/// Needs a QCoreApplication.
PHOSPHORPATHS_EXPORT QStringList commonTranslationDirs();

/// Installs the catalog @p name for the current locale (QLocale()) on @p app,
/// from the first of @p searchDirs that has one. The translator is a child of
/// @p app, so it lives as long as the application object. Returns false, and
/// installs nothing, when no directory has the catalog.
PHOSPHORPATHS_EXPORT bool installTranslationCatalog(QCoreApplication* app, const QString& name,
                                                    const QStringList& searchDirs);

/// Installs each of @p appCatalogs from appTranslationDirs(), then each of
/// @p commonCatalogs from commonTranslationDirs(), in that order. Qt asks the
/// catalog installed last first, so a string in two catalogs comes from the
/// later one.
///
/// Call it once for each application object, after it is created. A second
/// call on the same object installs the catalogs again. A process that
/// replaces its application object, for example one that parses its command
/// line on a QCoreApplication before it makes a QGuiApplication, calls it
/// again for the new object.
PHOSPHORPATHS_EXPORT void loadTranslations(QCoreApplication* app, const QStringList& appCatalogs,
                                           const QStringList& commonCatalogs = {});

} // namespace PhosphorPaths
