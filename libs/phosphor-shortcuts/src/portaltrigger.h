// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QKeySequence>
#include <QString>

namespace PhosphorShortcuts {

/// @p sequence in the form of the XDG shortcuts specification, which the
/// preferred_trigger of the GlobalShortcuts portal has: "LOGO+a" for Meta+A.
/// The key has the name of its keysym. Empty for what that form cannot say: a
/// sequence of several key presses, a key of the keypad, or a key with no name
/// here.
QString portalTrigger(const QKeySequence& sequence);

} // namespace PhosphorShortcuts
