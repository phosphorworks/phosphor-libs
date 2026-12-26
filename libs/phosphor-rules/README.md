<!-- SPDX-FileCopyrightText: 2026 Phosphor Works Team -->
<!-- SPDX-License-Identifier: LGPL-2.1-or-later -->

# phosphor-rules

phosphor-rules is the generic window and context rule engine. It has one composable match-expression language, one
registry of actions, one serialization format, and one evaluation pipeline with a match cache.

## Responsibility

The library matches a window or a context against a set of rules, and resolves the actions that apply. It has no QML
and no D-Bus. `RuleStore` is its only QObject.

The library has no action vocabulary. The `ActionRegistry` starts empty. The library or app that owns the meaning of
an action registers its descriptor and its evaluator scopes at the composition root of each process, before a rule
loads.

The built-in match fields are the window and context attributes that every window manager has: app id, class,
title, screen, desktop, activity, size and the state flags. A consumer adds the terms of its own domain to the
`FieldRegistry` in the same way.

## Key types

| Header | Purpose |
|---|---|
| `MatchTypes.h` | `Field` / `Operator` enums, the built-in field table and strict string conversion |
| `FieldRegistry.h` | `FieldDefinition` and `FieldRegistry`: the match fields that a consumer registers |
| `WindowQuery.h` | The attribute bag that an expression is evaluated against |
| `MatchExpression.h` | Composable leaf/composite predicate tree, JSON, cached regex |
| `RuleAction.h` | `RuleAction`, `ActionDescriptor`, `ParamSchema`, `EvaluatorScope` and `ActionRegistry` |
| `Rule.h` | `{ id, name, enabled, priority, match, actions, managed }` |
| `RuleSet.h` | Ordered collection, monotonic revision, `rules.json` I/O |
| `CompiledRuleTable.h` | Flat short-circuit rule bytecode, `ResolvedActions`, and bounded `RuleMatchCache` |
| `RuleEvaluator.h` | Descending-priority resolution over `CompiledRuleTable` and the per-window match cache |

## Use

```cpp
#include <PhosphorRules/PhosphorRules.h>

using namespace PhosphorRules;

// At the composition root: register the vocabulary once.
ActionRegistry::instance().registerAction(ActionDescriptor{
    .type = QStringLiteral("setColor"),
    .slotFor = [](const QJsonObject&) { return QStringLiteral("color"); },
    .validate = [](const QJsonObject& p) { return p.value(QStringLiteral("value")).isString(); },
    .allowedKeys = {QStringLiteral("value")},
});

RuleAction color;
color.type = QStringLiteral("setColor");
color.params.insert(QStringLiteral("value"), QStringLiteral("#ff336699"));

Rule rule;
rule.id = QUuid::createUuid();
rule.name = QStringLiteral("example color");
rule.priority = 100;
rule.match = MatchExpression::makeLeaf(Field::AppId, Operator::Equals, QStringLiteral("org.example.App"));
rule.actions = {color};

RuleSet set;
set.addRule(rule);             // false if the rule is invalid or its id is taken
RuleEvaluator evaluator(set);  // the caller keeps the set alive

WindowQuery query;
query.appId = QStringLiteral("org.example.App");
const ResolvedActions result = evaluator.resolve(query);
if (const std::optional<RuleAction> applied = result.slot(QStringLiteral("color"))) {
    // apply applied->params
}
```

## Registered fields

A consumer registers a field as data: an id at or above `FirstRegisteredField`, the wire string, the value kind, the
source (window or context), the operators, a default value and editor hints.

```cpp
inline constexpr Field Stage{FirstRegisteredField};

FieldRegistry::instance().registerField(FieldDefinition{
    .field = Stage,
    .wire = QStringLiteral("stage"),
    .type = FieldType::String,
    .source = FieldSource::Context,
    .operators = {Operator::Equals},
    .defaultValue = QString(), // present on every query, empty when unknown
});

WindowQuery query;
query.registeredValues.insert(Stage, QStringLiteral("live"));
```

The classifier functions of `MatchTypes.h` answer for a registered field as for a built-in one. A field with no
default value is absent from a query that carries no value for it, so a positive leaf on it is false.

A leaf on a field that the process did not register loads as an opaque leaf, with a warning, and is written back
unchanged. An expression that holds an opaque leaf never matches, also under a negation.

## Evaluation model

`RuleEvaluator` compiles enabled rules into a flat `CompiledRuleTable` once per rule-set and registry revision.
`RuleEvaluator::resolve()` walks the compiled table in **descending priority**, with ties broken by list order.
For each matching enabled rule, it keeps the **first action that fills each slot**. Actions in different slots
stack. The evaluator ignores a second action for a slot that is already filled. A matching rule with a terminal
action in the evaluator's terminal scope stops the walk. `RuleEvaluator::resolveCached()` stores verdicts in a
bounded `RuleMatchCache` with generational handles and O(1) oldest-entry eviction.

`ResolvedActions` makes a difference between a **slot-unfilled** result (`std::nullopt`) and a
**slot-filled-with-empty-params** result.

An empty `All{}` match expression is the **always-true catch-all**.

## Evaluator scopes

A consumer runs one `RuleEvaluator` for each slice of the rule set that it resolves. An `EvaluatorScope` describes
one of them as data: the terminal types that it honors, and the actions that it resolves (by domain and by tag).
`RuleEvaluator::useEvaluatorScope(scope)` reads the terminal types from it. `Rule::validationIssues()` reads
every registered scope to flag an action that a co-located terminal action cancels.

## Serialization

`RuleSet` reads and writes `rules.json` at `"_version": 4`. `fromJson` **refuses** all other versions. Schema
migration is the job of the config layer, never of the library. A malformed rule, or an action of a registered type
whose params its descriptor rejects, is dropped with a logged diagnostic, and the set still loads.

`RuleStore` is stricter, because a user can edit its file by hand. A rule with a mistake keeps the version that the
store read or wrote before. When there is none, the store leaves the whole rule out. All other rules count. A save
writes the wrong entry back unchanged, until the user corrects it or the program changes or removes that rule. The store
finds the version from before by `id`, so an entry with a broken `id` has none. A key that a rule does not have is no
mistake, and the next save drops it.

`RuleStore::mistakes()` gives one translated reason for each wrong rule, for
`PhosphorFsLoader::settingsFileMessage()`. It also tells whether the version from before counts. `RuleSet::mistakes()`
gives the reasons for a document that no store read. The words are in the translation context `RuleText`. The library
has no catalog for them. A host that translates its texts adds `src/matchexpression.cpp`, `src/rule.cpp`,
`src/ruleaction.cpp` and `src/ruleentries.cpp` to the sources of its own catalog.

An action of a type that the process did not register is kept as it is, with a warning, and written back unchanged.
No evaluator resolves it. Thus a process that registers only part of a vocabulary cannot delete the rest from the
file.

## Dependencies

- `Qt6::Core` (no `Qt6::Gui`)
- `PhosphorProtocol::Types`: PUBLIC, for `WindowType`
- `PhosphorIdentity`: PRIVATE, supplies the `AppIdMatches` operator
