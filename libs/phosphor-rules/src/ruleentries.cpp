// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "ruleentries.h"

#include <PhosphorRules/RuleSet.h>

#include "rulelogging.h"
#include "rulestext.h"

#include <QSet>

namespace PhosphorRules {

QList<RuleEntry> readRuleEntries(const QJsonArray& rules)
{
    QList<RuleEntry> entries;
    entries.reserve(rules.size());
    QSet<QUuid> found;
    for (const QJsonValue& source : rules) {
        const QJsonObject object = source.toObject();
        RuleEntry entry;
        entry.source = source;
        entry.id = QUuid::fromString(object.value(QLatin1StringView("id")).toString());
        QString reason;
        if (!source.isObject()) {
            reason = RuleText::tr("the text must be between { and }");
        } else if (auto rule = Rule::parse(object); !rule) {
            reason = rule.error();
        } else if (found.contains(entry.id)) {
            reason = RuleText::tr("id is the same as in another rule");
        } else {
            found.insert(entry.id);
            entry.rule = *std::move(rule);
        }
        if (!reason.isEmpty()) {
            const QString name = object.value(QLatin1StringView("name")).toString().simplified();
            //: %1 is the name of a rule or its number in the file, %2 the reason ("priority must be a whole number")
            entry.mistake = name.isEmpty()
                ? RuleText::tr("in rule %1, %2").arg(QString::number(entries.size() + 1), reason)
                : RuleText::tr("in the rule \"%1\", %2").arg(name, reason);
        }
        entries.append(std::move(entry));
    }
    return entries;
}

QString documentMistake(const QJsonObject& root)
{
    const QJsonValue version = root.value(QLatin1StringView("_version"));
    if (!version.isDouble() || version.toInt() != RuleSet::SchemaVersion) {
        return RuleText::tr("%1 must be %2").arg(QStringLiteral("_version"), QString::number(RuleSet::SchemaVersion));
    }
    const QJsonValue rules = root.value(QLatin1StringView("rules"));
    return rules.isUndefined() || rules.isArray() ? QString()
                                                  : RuleText::tr("%1 must be a list").arg(QStringLiteral("rules"));
}

void logValidationIssues(const Rule& rule)
{
    // Semantic compatibility check — distinct from the structural validation of
    // the loaders. The rule is kept even on issue: a hand-edited store can
    // legitimately carry an action/match mismatch the user wants to see (and
    // fix from the settings UI) rather than have silently dropped. Settings
    // re-runs the same check to badge the offending rule.
    for (const ValidationIssue& issue : rule.validationIssues()) {
        qCWarning(lcRule).nospace() << "Rule has a validation issue — keeping the rule. id: " << rule.id.toString()
                                    << " action index: " << issue.actionIndex << " action type: " << issue.actionType
                                    << " message: " << issue.message;
    }
}

} // namespace PhosphorRules
