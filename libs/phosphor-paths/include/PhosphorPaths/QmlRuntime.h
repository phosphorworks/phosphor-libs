// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorPaths/phosphorpaths_export.h>

class QVersionNumber;

namespace PhosphorPaths {

// Settings of the QML runtime that every app of the suite applies the same way
// at startup.

/// Turns off the incremental garbage collector of the QML engine when the Qt
/// that runs has a known defect in it. Call it in main(), before the first
/// QJSEngine or QQmlEngine, for example before the application object. Each
/// engine reads the setting when it is created.
///
/// Qt 6.8 to 6.12.1 can destroy the JavaScript wrapper of a live object
/// during an incremental collection (QTBUG-152364). The functions and the
/// declared properties of the object then read as undefined, which logs
/// "Cannot find member data" and "is not a function". Below Qt 6.12.2, it
/// sets QV4_GC_TIMELIMIT to 0, so that each collection runs in one step. A
/// Qt that has the fix as a backport also gets the setting, which costs
/// longer pauses of the collector only.
///
/// It keeps a value of QV4_GC_TIMELIMIT that the user set and that the engine
/// reads as a number. It replaces an empty value or another text, because the
/// engine reads those as unset.
///
/// Returns true when it set the variable. Child processes inherit it. When
/// it returns true, a process that starts other programs (a shell or a
/// launcher) removes QV4_GC_TIMELIMIT from their environment. QML that runs
/// in a process with another main(), such as a plugin of another program,
/// does not get the setting.
PHOSPHORPATHS_EXPORT bool applyQmlRuntimeFixes();

/// applyQmlRuntimeFixes() for the Qt version @p runtime, for tests.
PHOSPHORPATHS_EXPORT bool applyQmlRuntimeFixes(const QVersionNumber& runtime);

} // namespace PhosphorPaths
