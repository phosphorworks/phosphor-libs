// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/Rule.h>

#include <QHash>
#include <QJsonArray>
#include <QJsonValue>

#include "rulelogging.h"
#include "rulestext.h"

#include <algorithm>

namespace PhosphorRules {

namespace {

constexpr QLatin1StringView kKeyId{"id"};
constexpr QLatin1StringView kKeyName{"name"};
constexpr QLatin1StringView kKeyEnabled{"enabled"};
constexpr QLatin1StringView kKeyPriority{"priority"};
constexpr QLatin1StringView kKeyMatch{"match"};
constexpr QLatin1StringView kKeyActions{"actions"};
constexpr QLatin1StringView kKeyManaged{"managed"};
constexpr QLatin1StringView kKeyType{"type"};

} // namespace

namespace {

/// The field of a leaf whose value has a type that the evaluation would read as
/// false, 0 or an empty text. MatchExpression::isValid() checks the numbers.
std::optional<QString> fieldWithWrongValue(const MatchExpression& match)
{
    if (match.isOpaque()) {
        return std::nullopt;
    }
    if (match.kind() != MatchExpression::Kind::Leaf) {
        for (const MatchExpression& child : match.children()) {
            if (auto field = fieldWithWrongValue(child)) {
                return field;
            }
        }
        return std::nullopt;
    }
    const auto& predicate = match.predicate();
    const std::optional<FieldType> type = fieldType(predicate.field);
    const QString text = predicate.value.toString();
    bool isRight = true;
    if (type == FieldType::Bool) {
        // The words and numbers that toBool() reads as the user means them.
        isRight = predicate.value.metaType().id() == QMetaType::Bool
            || QStringList{QStringLiteral("true"), QStringLiteral("false"), QStringLiteral("0"), QStringLiteral("1")}
                   .contains(text, Qt::CaseInsensitive);
    } else if (type == FieldType::Enum) {
        predicate.value.toInt(&isRight);
        isRight = isRight && predicate.value.toDouble() == predicate.value.toInt();
    } else if (type == FieldType::String) {
        // A number has a text. A list, an object and null have none.
        isRight = !text.isEmpty() || predicate.value.metaType().id() == QMetaType::QString;
    }
    return isRight ? std::nullopt : std::optional(fieldToString(predicate.field));
}

} // namespace

bool Rule::isValid() const
{
    if (id.isNull()) {
        return false;
    }
    // The strict loader refuses such a value, so a store must not write one.
    if (!match.isValid() || fieldWithWrongValue(match)) {
        return false;
    }
    // Reject zero-action rules — `Rule::fromJson` already drops them
    // on load (a rule with no actions cannot fill any slot, so it is dead
    // weight in the priority-order walk). Mirroring the loader's predicate
    // here closes the door on a programmatic path that could put a
    // zero-action rule into the store via `setRules`/`addRule`; without
    // the check the rule lives in memory until the next save/load
    // round-trip silently drops it.
    if (actions.isEmpty()) {
        return false;
    }
    const ActionRegistry& registry = ActionRegistry::instance();
    for (const RuleAction& action : actions) {
        if (action.type.isEmpty()) {
            return false;
        }
        // An action of an unregistered type is opaque: the rule keeps it and
        // writes it back, and no evaluator resolves it (see fromJson).
        // The loader refuses an undeclared param, so a store must not write one.
        if (registry.isRegistered(action.type) && (!registry.validate(action) || registry.undeclaredParam(action))) {
            return false;
        }
    }
    return true;
}

bool Rule::hasTerminalAction() const
{
    for (const RuleAction& action : actions) {
        if (ActionRegistry::instance().isTerminal(action)) {
            return true;
        }
    }
    return false;
}

QList<ValidationIssue> Rule::validationIssues() const
{
    QList<ValidationIssue> issues;

    // Compute the match's domain once — context-only iff every leaf references
    // a context field, i.e. a `FieldSource::Context` row of `kFieldTable`
    // (fieldIsContext). The catch-all is context-only by this definition and so
    // is compatible with every action.
    const bool matchIsContextOnly = match.isContextOnly();

    for (int i = 0; i < actions.size(); ++i) {
        const RuleAction& action = actions.at(i);
        const ActionDomain domain = ActionRegistry::instance().domainFor(action);
        if (domain == ActionDomain::Context && !matchIsContextOnly) {
            // The action fills a slot consumed during context resolution, but
            // the match references a window-property field — that leaf
            // evaluates false on the windowless context query, so the action
            // silently never fires. Flag the pairing.
            ValidationIssue issue;
            issue.code = ValidationIssue::Code::ContextActionWithWindowMatch;
            issue.actionIndex = i;
            issue.actionType = action.type;
            issue.message = QStringLiteral(
                                "Action `%1` is a context-mode action but the rule's match references window-property "
                                "fields, so the action never fires during context resolution.")
                                .arg(action.type);
            issues.append(issue);
        }
    }

    // A terminal action co-located with an action that the same evaluator
    // resolves: the terminal action stops that evaluator's walk the moment it
    // matches, so the co-located action may be dropped and lower-priority
    // rules are suppressed for the window. The registered EvaluatorScopes say
    // which evaluator honors which terminal types and resolves which
    // actions, so this check knows no action type. An action that no scope
    // honoring the terminal action resolves mixes freely with it.
    const ActionRegistry& registry = ActionRegistry::instance();
    const QList<EvaluatorScope> scopes = registry.evaluatorScopes();
    for (int i = 0; i < actions.size(); ++i) {
        const RuleAction& action = actions.at(i);
        const bool cancelled = std::any_of(scopes.cbegin(), scopes.cend(), [&](const EvaluatorScope& scope) {
            if (scope.terminalTypes.contains(action.type) || !registry.scopeResolves(scope, action)) {
                return false;
            }
            return std::any_of(actions.cbegin(), actions.cend(), [&](const RuleAction& other) {
                return scope.terminalTypes.contains(other.type);
            });
        });
        if (!cancelled) {
            continue;
        }
        ValidationIssue issue;
        issue.code = ValidationIssue::Code::TerminalActionWithEffectActions;
        issue.actionIndex = i;
        issue.actionType = action.type;
        issue.message = QStringLiteral(
                            "Action `%1` may not take effect: the rule also has a terminal exclusion action "
                            "that stops the rest of the rule from applying. "
                            "Put the exclusion on a separate rule.")
                            .arg(action.type);
        issues.append(issue);
    }

    // Duplicate slot fill: two SAME-TYPE actions on one rule resolving to the
    // SAME slot. Slot decoding is single-winner per (rule, type), so at most
    // one duplicate takes effect (which one depends on the consumer's decode
    // order) and the rest are dead weight — the exact shape a buggy rule
    // rebuild accretes. The key is (slot, type), NOT slot alone: distinct
    // types can deliberately share a slot, and a resolver that scopes its
    // slot by a param separates legitimate same-type pairs into distinct
    // slots. Unresolvable actions (empty slot) are skipped — the structural
    // isValid() pass already rejects those.
    QHash<QPair<QString, QString>, int> firstActionBySlotAndType;
    for (int i = 0; i < actions.size(); ++i) {
        const RuleAction& action = actions.at(i);
        const QString slot = registry.slotFor(action);
        if (slot.isEmpty()) {
            continue;
        }
        const auto key = qMakePair(slot, action.type);
        const auto it = firstActionBySlotAndType.constFind(key);
        if (it == firstActionBySlotAndType.constEnd()) {
            firstActionBySlotAndType.insert(key, i);
            continue;
        }
        ValidationIssue issue;
        issue.code = ValidationIssue::Code::DuplicateSlotActions;
        issue.actionIndex = i;
        issue.actionType = action.type;
        issue.message = QStringLiteral(
                            "Action `%1` fills slot `%2`, which an earlier action of the same type "
                            "on this rule already fills; only one of them takes effect.")
                            .arg(action.type, slot);
        issues.append(issue);
    }
    return issues;
}

bool Rule::operator==(const Rule& other) const
{
    return id == other.id && name == other.name && enabled == other.enabled && priority == other.priority
        && match == other.match && actions == other.actions && managed == other.managed;
}

QJsonObject Rule::toJson() const
{
    QJsonObject o;
    // QUuid::toString() emits braces — the project convention for everything
    // except filesystem paths.
    o.insert(kKeyId, id.toString());
    o.insert(kKeyName, name);
    o.insert(kKeyEnabled, enabled);
    o.insert(kKeyPriority, priority);
    o.insert(kKeyMatch, match.toJson());
    QJsonArray actionsArr;
    for (const RuleAction& action : actions) {
        actionsArr.append(action.toJson());
    }
    o.insert(kKeyActions, actionsArr);
    // Only emit `managed` for the built-in rules it applies to — user rules
    // (the overwhelming majority) stay free of the key, and its absence loads
    // back as false.
    if (managed) {
        o.insert(kKeyManaged, true);
    }
    return o;
}

namespace {

/// An action of an unregistered type, as it is. This process may register only
/// part of the vocabulary; dropping the action here would delete it from the
/// file at the next save.
std::optional<RuleAction> opaqueAction(const QJsonObject& obj, const QUuid& ruleId)
{
    const QString type = obj.value(kKeyType).toString();
    if (type.isEmpty() || ActionRegistry::instance().isRegistered(type)) {
        return std::nullopt;
    }
    qCWarning(lcRule) << "Rule action type is not registered — keeping it unresolved. type:" << type
                      << "rule id:" << ruleId.toString();
    RuleAction opaque;
    opaque.type = type;
    opaque.params = obj;
    opaque.params.remove(kKeyType);
    return opaque;
}

/// The fields and the match, without the actions.
std::expected<Rule, QString> ruleWithoutActions(const QJsonObject& obj)
{
    Rule rule;
    rule.id = QUuid::fromString(obj.value(kKeyId).toString());
    if (rule.id.isNull()) {
        return std::unexpected(RuleText::tr("id must be a UUID"));
    }
    rule.name = obj.value(kKeyName).toString();
    // `enabled` defaults to true when absent — a rule with no flag is on.
    rule.enabled = obj.value(kKeyEnabled).toBool(true);
    rule.priority = obj.value(kKeyPriority).toInt(0);
    rule.managed = obj.value(kKeyManaged).toBool(false);

    const QJsonValue matchValue = obj.value(kKeyMatch);
    if (!matchValue.isObject()) {
        return std::unexpected(RuleText::tr("match must be between { and }"));
    }
    auto match = MatchExpression::parse(matchValue.toObject());
    if (!match) {
        return std::unexpected(match.error());
    }
    rule.match = *std::move(match);
    return rule;
}

} // namespace

std::optional<Rule> Rule::fromJson(const QJsonObject& obj)
{
    auto rule = ruleWithoutActions(obj);
    if (!rule) {
        qCWarning(lcRule).noquote() << "Rule: dropping the rule" << obj.value(kKeyId).toString()
                                    << obj.value(kKeyName).toString() << ":" << rule.error();
        return std::nullopt;
    }

    // Individual malformed actions are dropped (with a diagnostic) rather
    // than dropping the whole rule — a rule may still be partly useful.
    for (const QJsonValue& v : obj.value(kKeyActions).toArray()) {
        if (!v.isObject()) {
            qCWarning(lcRule) << "Rule action is not an object — dropping action. rule id:" << rule->id.toString();
            continue;
        }
        auto action = opaqueAction(v.toObject(), rule->id);
        if (!action) {
            action = RuleAction::fromJson(v.toObject());
        }
        if (action) {
            rule->actions.append(*action);
        }
    }
    // A rule with zero loadable actions is inert — drop it so the set stays
    // free of dead weight, mirroring the strict-loader discipline.
    if (rule->actions.isEmpty()) {
        qCWarning(lcRule) << "Rule has no valid actions — dropping rule. id:" << rule->id.toString();
        return std::nullopt;
    }
    return *std::move(rule);
}

std::expected<Rule, QString> Rule::parse(const QJsonObject& obj)
{
    auto rule = ruleWithoutActions(obj);
    if (!rule) {
        return rule;
    }
    const auto isWrong = [&obj](QLatin1StringView key, QJsonValue::Type type) {
        const QJsonValue value = obj.value(key);
        return !value.isUndefined() && value.type() != type;
    };
    if (isWrong(kKeyName, QJsonValue::String)) {
        return std::unexpected(RuleText::tr("%1 must be a text").arg(kKeyName));
    }
    for (const QLatin1StringView flag : {kKeyEnabled, kKeyManaged}) {
        if (isWrong(flag, QJsonValue::Bool)) {
            return std::unexpected(RuleText::tr("%1 must be true or false").arg(flag));
        }
    }
    // toInt() gives the default for a fraction and for a number outside of int.
    const QJsonValue priority = obj.value(kKeyPriority);
    if (!priority.isUndefined() && priority.toInt(0) != priority.toInt(1)) {
        return std::unexpected(RuleText::tr("%1 must be a whole number").arg(kKeyPriority));
    }

    if (const auto field = fieldWithWrongValue(rule->match)) {
        return std::unexpected(
            RuleText::tr("the operator or the value for the field \"%1\" is not possible").arg(*field));
    }

    const QJsonValue actions = obj.value(kKeyActions);
    if (!actions.isArray()) {
        return std::unexpected(RuleText::tr("%1 must be a list").arg(kKeyActions));
    }
    for (const QJsonValue& v : actions.toArray()) {
        if (!v.isObject()) {
            return std::unexpected(RuleText::tr("each entry of %1 must be between { and }").arg(kKeyActions));
        }
        if (auto opaque = opaqueAction(v.toObject(), rule->id)) {
            rule->actions.append(*std::move(opaque));
            continue;
        }
        auto action = RuleAction::parse(v.toObject());
        if (!action) {
            return std::unexpected(action.error());
        }
        rule->actions.append(*std::move(action));
    }
    if (rule->actions.isEmpty()) {
        return std::unexpected(RuleText::tr("%1 must have an entry").arg(kKeyActions));
    }
    return rule;
}

} // namespace PhosphorRules
