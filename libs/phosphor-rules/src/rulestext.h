// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QCoreApplication>

namespace PhosphorRules {

/// The texts about a wrong rule, which a program shows to the user. They have
/// no capital letter and no period, as each reason of a settings file. The
/// class has the name of the context: lupdate uses it when it does not resolve
/// this header.
class RuleText
{
    Q_DECLARE_TR_FUNCTIONS(RuleText)
};

} // namespace PhosphorRules
