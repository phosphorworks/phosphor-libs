// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QLatin1StringView>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <expected>
#include <functional>
#include <optional>

#include "phosphorrules_export.h"

// This library ships no action vocabulary. The registry starts empty, and the
// library or app that owns the meaning of an action registers its descriptor
// (type id, slot, params, tags) at its composition root.

namespace PhosphorRules {

/**
 * @brief Which evaluation pass an action contributes to.
 *
 * The evaluator runs two distinct query shapes against the rule set:
 *  - **Context queries** (windowless) — issued by the screen/desktop/activity
 *    resolution paths to ask "what does this context use?".
 *    They carry only `ScreenId` / `VirtualDesktop` / `Activity`; every
 *    window-property predicate evaluates false against them.
 *  - **Window queries** — issued per window to ask "what per-window behavior
 *    applies?". They carry both window properties and the window's context.
 *
 * An action's domain selects which query shape can fill its slot. Authoring a
 * @c Context action with a match that pins window properties produces a rule
 * that silently never fires (the window predicate fails during context
 * resolution); the validator (`Rule::validationIssues()`) flags exactly
 * this case so the picker UI and the JSON loader can surface it.
 */
enum class ActionDomain : int {
    Context = 0, ///< fills slots consumed by context (screen/desktop/activity) resolution
    Window = 1, ///< fills slots consumed by per-window evaluation
};

/**
 * @brief One action carried by a Rule.
 *
 * A RuleAction is a `{ type, params }` pair. The `type` selects an
 * ActionDescriptor in the ActionRegistry; the descriptor maps the action to
 * a **slot** and validates/serializes its `params`.
 *
 * Conflict resolution during evaluation is **first-matching-rule-wins per
 * slot** — actions in different slots stack, actions in the same slot do not.
 * Some action types compute their slot from a `params` field (an action can
 * be scoped by an event that it names), so the slot is resolved through the
 * registry rather than stored on the action.
 */
struct PHOSPHORRULES_EXPORT RuleAction
{
    QString type; ///< registered action type id
    /// Action-specific payload. NOTE: `"type"` is a **reserved param key** —
    /// `toJson()` writes `type` inline alongside `params`, so a `params`
    /// entry keyed `"type"` is clobbered on serialization (and stripped on
    /// load). A free-form `acceptAny` action must not use `"type"` as a
    /// payload key.
    QJsonObject params; ///< action-specific payload

    bool operator==(const RuleAction& other) const
    {
        return type == other.type && params == other.params;
    }
    bool operator!=(const RuleAction& other) const
    {
        return !(*this == other);
    }

    QJsonObject toJson() const;

    /// Strict loader — validates against the ActionRegistry; returns nullopt
    /// for an unregistered type or params that fail descriptor validation.
    static std::optional<RuleAction> fromJson(const QJsonObject& obj);

    /// As @ref fromJson, with the translated reason of a failure for a message
    /// to the user.
    static std::expected<RuleAction, QString> parse(const QJsonObject& obj);
};

/**
 * @brief Structural schema for one action param.
 *
 * The schema carries enough information for the editor UI to render an
 * input widget without the UI layer hand-maintaining a parallel per-type
 * switch. `kind` is a UI-side hint string. This library reads only the
 * structural kinds below. The registrant of an action can use any other kind
 * string for a picker of its own, and the editor dispatches on it. Labels
 * stay in the settings layer of the app, because they need translation.
 *
 * The optional fields are populated by kind:
 *   - `number` / `percent` may carry `min` / `max` (display-unit bounds)
 *     and `scale` (stored = display * scale; e.g. percent uses 0.01).
 *   - `enum` carries `enumWireValues` — the wire strings the picker
 *     offers; labels for each are translated upstream.
 *   - `bool` is a toggle (wire value is a JSON bool); may carry
 *     `defaultDisplay` (1.0 → seed true, 0.0 → seed false).
 *   - `string` may carry `max` as a CHARACTER cap on the trimmed value (not
 *     a display-unit bound): the editor's text field reads it as
 *     maximumLength and the validator rejects longer values at load.
 *   - `color` is a `#AARRGGBB` hex string (alpha-first, matching
 *     QColor::HexArgb); seeded by the settings layer's `defaultPayloadFor`
 *     "color" branch (defaultDisplay is a double, so it cannot carry a color
 *     seed). Shorter `#RGB`/`#RRGGBB` shapes still load for hand-edited values.
 *   - a picker kind of the registrant normally carries no schema state,
 *     though it MAY carry advisory bounds that the editor reads (an ordinal
 *     range, or a per-character `max` on a name-like kind).
 */
struct PHOSPHORRULES_EXPORT ParamSchema
{
    QString key{}; ///< wire param key in `RuleAction::params`
    QString kind{}; ///< UI kind hint — see struct doc
    std::optional<double> min{}; ///< inclusive lower bound, in display units
    std::optional<double> max{}; ///< inclusive upper bound, in display units
    std::optional<double> scale{}; ///< stored = display * scale; nullopt for unscaled kinds
    /// Initial display-unit value for the editor when a fresh rule is created.
    /// Falls back to `min` when unset. Needed for kinds whose `min` is a valid
    /// but undesirable starting value, such as an opacity whose `min` of 0
    /// would seed an invisible window.
    std::optional<double> defaultDisplay{};
    QStringList enumWireValues{}; ///< wire values for `kind == "enum"`; empty otherwise
};

// ── Action tags ──────────────────────────────────────────────────────────
// A tag is a plain string that the registrant of an action defines. Tags
// classify actions into overlapping groups: consumers ask
// `ActionRegistry::hasTag()` / `typesWithTag()` instead of keeping parallel
// lists of type ids, and an EvaluatorScope selects the actions it resolves by
// tag. This library defines no tag.

/**
 * @brief One evaluator of a consumer, described as data.
 *
 * A consumer runs a RuleEvaluator for each slice of the rule set that it
 * resolves (for example one for placement, one for appearance). Each one
 * honors some terminal action types (RuleEvaluator::setTerminalActionScope, RuleEvaluator::useEvaluatorScope)
 * and resolves some of the other actions. A registered scope says both, so
 * that `Rule::validationIssues()` can tell which co-located actions a terminal
 * action cancels, without knowing any action type.
 *
 * The scope resolves an action when the action's type is registered, it is
 * not terminal (or @ref resolvesTerminalActions is set), its domain is
 * @ref domain (when set), it carries one of @ref includeTags (when not
 * empty), and it carries none of @ref excludeTags.
 */
struct PHOSPHORRULES_EXPORT EvaluatorScope
{
    QString name; ///< unique id of the scope
    QStringList terminalTypes{}; ///< the terminal action types this evaluator honors
    std::optional<ActionDomain> domain{}; ///< resolves only actions of this domain; nullopt for any
    QStringList includeTags{}; ///< when not empty, resolves only actions with one of these tags
    QStringList excludeTags{}; ///< resolves no action with one of these tags
    bool resolvesTerminalActions = false; ///< also resolves terminal actions outside terminalTypes
};

/**
 * @brief Static metadata describing one registered action type.
 *
 * Adding a future rule type is registering one of these — no new matcher, no
 * new file, no new UI page. The descriptor owns:
 *   - the `slotFor` resolver (a function, so that an action can scope its
 *     slot by one of its params),
 *   - a `validate` predicate run on load,
 *   - the set of param keys the action accepts (`allowedKeys`) — the strict
 *     loader rejects any action carrying a key not in this set,
 *   - whether the action is **terminal** (an exclusion that stops
 *     evaluation),
 *   - the structural `params` schema consumed by the editor UI,
 *   - the `userAuthorable` visibility flag used by the action-type picker
 *     to filter out actions that are registered for back-compat / loader
 *     completeness but should not appear in the new-rule wizard, and
 *   - `category` / `displayOrder` / `tags` for UI grouping and consumer-side
 *     filtering.
 */
struct PHOSPHORRULES_EXPORT ActionDescriptor
{
    /// Function shape that resolves the slot for a concrete action's params.
    /// Hoisted to a type alias so the registry initializer body stays
    /// readable (the std::function template is verbose enough that inlining
    /// it at every descriptor pushes the literal off-screen).
    using SlotResolver = std::function<QString(const QJsonObject& params)>;
    using Validator = std::function<bool(const QJsonObject& params)>;

    QString type{}; ///< the action type id
    /// Resolves the slot for a concrete action's params. Returning an empty
    /// string means the action contributes no slot (treated as invalid).
    SlotResolver slotFor{};
    /// Returns true if @p params is a well-formed payload for this type.
    Validator validate{};
    /// Terminal actions (exclusions) stop evaluation once their rule
    /// matches, within the evaluator's terminal-action scope, see
    /// RuleEvaluator::setTerminalActionScope.
    bool terminal = false;
    /// The complete set of param keys this action type accepts. The strict
    /// loader (`RuleAction::fromJson`) rejects an action whose `params`
    /// carries any key outside this set. An **empty** set disables the
    /// strict-key check — used for free-form / future-extensible action
    /// types whose params payload is deliberately open.
    QStringList allowedKeys{};
    /// Which evaluation pass the action contributes to — see @ref ActionDomain.
    /// The validator combines this with the rule's match expression to detect
    /// rules that silently never fire (a context action against a match that
    /// pins window properties).
    ActionDomain domain = ActionDomain::Window;
    /// Structural per-param schema consumed by the editor UI. Order is
    /// the order the editor renders the param widgets in. An action with
    /// no params leaves this empty.
    QList<ParamSchema> params{};
    /// True when the action should appear in the editor's "add rule"
    /// type picker. Set to false on actions that are registered for
    /// loader / back-compat completeness but whose semantics aren't
    /// authorable through the standard wizard (e.g. an action whose
    /// runtime consumer hasn't shipped yet).
    bool userAuthorable = true;
    /// UI grouping category for the action-type picker. Actions with the
    /// same category are clustered together; empty means uncategorized.
    QString category{};
    /// Intended sort key within a category (lower = earlier). Advisory only
    /// today: the shipped picker sorts within a category alphabetically by
    /// label and no consumer reads this field.
    int displayOrder = 0;
    /// Behavioral tags for consumer-side filtering, defined by the
    /// registrant. Use `ActionRegistry::hasTag()` / `typesWithTag()` for
    /// queries.
    QStringList tags{};
};

/**
 * @brief Process-wide registry of action descriptors.
 *
 * The registry starts empty: this library registers no action. The owner of
 * a vocabulary registers its descriptors and evaluator scopes at the
 * composition root of each process, before any rule loads. The registry is
 * the single source of truth for an action's slot, validation, and terminal
 * flag — `RuleAction`, `RuleEvaluator`, and the loaders all consult it.
 */
class PHOSPHORRULES_EXPORT ActionRegistry
{
public:
    /// The shared process-wide registry. It is empty until a consumer
    /// registers its vocabulary.
    static ActionRegistry& instance();

    /// Register (or replace) a descriptor.
    void registerAction(const ActionDescriptor& descriptor);

    /// Remove a previously-registered descriptor. Returns true if @p type
    /// was present and removed, false otherwise. Counterpart to
    /// @ref registerAction so tests / future consumers can symmetrically
    /// undo a registration (without it, every test-time sentinel would
    /// leak into the process-wide singleton for the remainder of the
    /// test binary's lifetime).
    bool unregisterAction(const QString& type);

    /// True if @p type names a registered action.
    bool isRegistered(const QString& type) const;

    /// The descriptor for @p type, or nullopt if unregistered.
    std::optional<ActionDescriptor> descriptor(const QString& type) const;

    /// The slot a concrete @p action resolves to, or an empty string if the
    /// type is unregistered or its descriptor rejects the params.
    QString slotFor(const RuleAction& action) const;

    /// True if @p action is a terminal action.
    bool isTerminal(const RuleAction& action) const;

    /// True if @p action passes its descriptor's validation.
    bool validate(const RuleAction& action) const;

    /// The first param of @p action that its descriptor does not declare. Empty
    /// for an unregistered type and for a descriptor with free-form params.
    std::optional<QString> undeclaredParam(const RuleAction& action) const;

    /// The evaluation domain @p action contributes to, or @c ActionDomain::Window
    /// for an unregistered type (the conservative default — window evaluation
    /// is the broader query shape, so an unknown action gets the looser
    /// compatibility check rather than being silently flagged as a context
    /// mismatch).
    ActionDomain domainFor(const RuleAction& action) const;

    /// All registered type ids — for UI enumeration / tests.
    QStringList registeredTypes() const;

    /// True if the descriptor for @p type carries @p tag.
    bool hasTag(const QString& type, QLatin1StringView tag) const;

    /// All registered type ids whose descriptor carries @p tag.
    QStringList typesWithTag(QLatin1StringView tag) const;

    /// The wire param key whose schema `kind` is @p kind for @p type, or an
    /// empty string when @p type declares no such param (including an
    /// unregistered type).
    ///
    /// Lets a consumer ask a STRUCTURAL question about an action ("is this one
    /// scoped to an event?") without maintaining its own list of type ids. A
    /// consumer that hardcodes such a list drifts silently the day another
    /// action of the same shape is registered; this reads the same descriptor
    /// the editor renders from, so it cannot.
    ///
    /// The first match wins. No descriptor declares two params of one kind.
    QString paramKeyOfKind(const QString& type, QLatin1StringView kind) const;

    /// Register (or replace) an evaluator scope, keyed by its name.
    void registerEvaluatorScope(const EvaluatorScope& scope);

    /// Remove the evaluator scope @p name. Returns true if it was present.
    bool unregisterEvaluatorScope(const QString& name);

    /// The evaluator scope @p name, or nullopt if none is registered.
    std::optional<EvaluatorScope> evaluatorScope(const QString& name) const;

    /// Every registered evaluator scope, sorted by name.
    QList<EvaluatorScope> evaluatorScopes() const;

    /// True if @p scope resolves @p action (see EvaluatorScope). False for an
    /// unregistered type: no evaluator resolves an action it does not know.
    bool scopeResolves(const EvaluatorScope& scope, const RuleAction& action) const;

    /// Monotonic revision bumped whenever an action or scope registration changes.
    quint64 revision() const noexcept
    {
        return m_revision;
    }

private:
    ActionRegistry() = default;

    QHash<QString, ActionDescriptor> m_descriptors;
    QHash<QString, EvaluatorScope> m_scopes;
    quint64 m_revision = 0;
};

} // namespace PhosphorRules
