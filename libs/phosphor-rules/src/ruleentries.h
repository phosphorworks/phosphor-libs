// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorRules/Rule.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QUuid>

#include <optional>

namespace PhosphorRules {

/// One entry of `rules` in a rules file.
struct RuleEntry
{
    /// The entry as the file has it.
    QJsonValue source;
    /// Null when the entry has no usable id.
    QUuid id;
    /// Empty for an entry with a mistake.
    std::optional<Rule> rule;
    /// The mistake with the name of the rule. Empty when there is none.
    QString mistake;
};

/// Reads each entry with Rule::parse(). Of several entries with one id, the
/// first good one counts and the others have a mistake.
[[nodiscard]] QList<RuleEntry> readRuleEntries(const QJsonArray& rules);

/// Why @p root is no rules file of this version. Empty when it is one. A file
/// without `rules` has no rules.
[[nodiscard]] QString documentMistake(const QJsonObject& root);

/// Writes the pairs that parse but have no effect into the log.
void logValidationIssues(const Rule& rule);

} // namespace PhosphorRules
