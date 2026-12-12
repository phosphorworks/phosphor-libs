// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Linked into each test program of the tree that can create a QML engine, by
// phosphor_apply_test_qml_runtime_fixes() (PhosphorTestQmlRuntime.cmake). It
// applies the QML runtime fixes before main(), so before the first engine of
// the test, as an app does at the top of its main().

#include <PhosphorPaths/QmlRuntime.h>

namespace {
[[maybe_unused]] const bool s_phosphorTestQmlRuntimeFixed = PhosphorPaths::applyQmlRuntimeFixes();
} // namespace
