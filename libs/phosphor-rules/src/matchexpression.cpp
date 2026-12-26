// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/MatchExpression.h>

#include <PhosphorIdentity/WindowId.h>

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>

#include <cmath>
#include <limits>

#include "rulelogging.h"
#include "rulestext.h"
#include "windowquery_internal.h"

namespace PhosphorRules {

namespace {

// Canonical JSON keys. `constexpr QLatin1StringView` lets call sites use the
// constants directly as QLatin1String without per-call wrapping.
constexpr QLatin1StringView kKeyField{"field"};
constexpr QLatin1StringView kKeyOp{"op"};
constexpr QLatin1StringView kKeyValue{"value"};
constexpr QLatin1StringView kKeyAll{"all"};
constexpr QLatin1StringView kKeyAny{"any"};
constexpr QLatin1StringView kKeyNone{"none"};

/// String comparison honoring the operator family. Case-insensitive
/// throughout, matching the design's string-match contract.
bool stringMatch(const QString& subject, Operator op, const QString& pattern)
{
    return Detail::matchStringGeneral(subject, op, pattern);
}

} // namespace

// ── Construction ────────────────────────────────────────────────────────

MatchExpression MatchExpression::makeLeaf(const Predicate& predicate)
{
    MatchExpression expr;
    expr.m_kind = Kind::Leaf;
    expr.m_predicate = predicate;
    // Compile the regex eagerly so evaluate() never mutates the expression
    // itself — evaluate() is then reentrant. Note this does NOT make copies
    // sharing the regex leaf concurrently evaluable: QRegularExpression::match()
    // mutates the shared instance. See the MatchExpression class doc.
    expr.ensureRegex();
    return expr;
}

MatchExpression MatchExpression::makeLeaf(Field field, Operator op, const QVariant& value)
{
    return makeLeaf(Predicate{field, op, value});
}

MatchExpression MatchExpression::makeComposite(Kind kind, const QList<MatchExpression>& children)
{
    MatchExpression expr;
    expr.m_kind = kind;
    expr.m_children = children;
    expr.m_hasOpaque = std::any_of(children.cbegin(), children.cend(), [](const MatchExpression& child) {
        return child.m_hasOpaque;
    });
    return expr;
}

MatchExpression MatchExpression::makeAll(const QList<MatchExpression>& children)
{
    return makeComposite(Kind::All, children);
}

MatchExpression MatchExpression::makeAny(const QList<MatchExpression>& children)
{
    return makeComposite(Kind::Any, children);
}

MatchExpression MatchExpression::makeNone(const QList<MatchExpression>& children)
{
    return makeComposite(Kind::None, children);
}

// ── Introspection ───────────────────────────────────────────────────────

bool MatchExpression::isContextOnly() const
{
    if (m_kind == Kind::Leaf) {
        // Table- and registry-derived so a new context field is classified
        // automatically. An opaque leaf's source is unknown: not context-only.
        return !isOpaque() && fieldIsContext(m_predicate.field);
    }
    // A composite is context-only iff every child is context-only AND the
    // composite carries at least one child. An empty `Any{}` is always-false
    // (vacuous OR over zero terms), an empty `None{}` is always-true
    // (vacuous NOT-any), and an empty `All{}` is the catch-all the default
    // ctor builds. The first two are not "context-only" in any useful
    // sense — they encode rule shapes that fire (or fail to fire) based on
    // no window context at all. The catch-all is genuinely context-only
    // by the same vacuous semantics but we keep the narrow `isCatchAll()`
    // accessor for it (declared in the header); returning false here
    // for empty Any/None lets `validationIssues()` flag those shapes as
    // sus rather than coercing them into context-only behavior.
    if (m_children.isEmpty()) {
        return m_kind == Kind::All;
    }
    for (const auto& child : m_children) {
        if (!child.isContextOnly()) {
            return false;
        }
    }
    return true;
}

bool MatchExpression::referencesAnyField(const QSet<Field>& fields) const
{
    if (m_kind == Kind::Leaf) {
        return !isOpaque() && fields.contains(m_predicate.field);
    }
    // Recurse through every child regardless of composite kind — a field
    // mentioned inside a `none{}` negation still counts as "the rule talks
    // about this field". An empty composite has no children and references
    // nothing.
    for (const auto& child : m_children) {
        if (child.referencesAnyField(fields)) {
            return true;
        }
    }
    return false;
}

bool MatchExpression::negatesAnyField(const QSet<Field>& fields) const
{
    // A leaf at the top level is a positive reference, never a negated one.
    if (m_kind == Kind::Leaf) {
        return false;
    }
    for (const auto& child : m_children) {
        if (m_kind == Kind::None) {
            // Everything under a None is negation-scoped: a leaf on one of the
            // fields here inverts on absence, and a nested composite under it
            // still sits inside the negation, so a plain referencesAnyField
            // walk is the right test for the whole subtree.
            if (child.referencesAnyField(fields)) {
                return true;
            }
        } else if (child.negatesAnyField(fields)) {
            return true;
        }
    }
    return false;
}

void MatchExpression::ensureRegex()
{
    if (m_kind != Kind::Leaf || m_predicate.op != Operator::Regex || m_compiledRegex) {
        return;
    }
    m_compiledRegex =
        std::make_shared<QRegularExpression>(m_predicate.value.toString(), QRegularExpression::CaseInsensitiveOption);
}

// ── Validation ──────────────────────────────────────────────────────────

bool MatchExpression::isValid() const
{
    if (m_kind != Kind::Leaf) {
        for (const auto& child : m_children) {
            if (!child.isValid()) {
                return false;
            }
        }
        return true;
    }
    if (isOpaque()) {
        return true;
    }

    const Field field = m_predicate.field;
    const Operator op = m_predicate.op;

    // The field must be known, and the operator one that its definition or
    // its value kind allows (AppIdMatches on AppId alone, the string
    // operators on string fields, the numeric comparisons on Int fields).
    if (!operatorsFor(field).contains(op)) {
        return false;
    }
    // A context string field (ScreenId / Activity / a registered one) with an
    // empty `Equals` value matches every query whose context value is empty,
    // e.g. every query with no activity, or every query of a registered field
    // whose empty default means "unknown". That is never an authored rule (the pickers only offer real values), so
    // reject it rather than let a hand-edited or corrupt store silently match
    // everything in that empty-context state. (The Contains/StartsWith/EndsWith/
    // Regex branches already reject empty patterns for the same reason.)
    if (op == Operator::Equals && fieldIsContext(field) && fieldIsString(field)
        && m_predicate.value.toString().isEmpty()) {
        return false;
    }
    // A Regex pattern must compile. The program was compiled eagerly by
    // ensureRegex() at construction — reuse it rather than recompiling.
    // Also reject an empty pattern: QRegularExpression("") is a valid
    // empty regex that matches at every position, turning the leaf into
    // an unintentional "match anything" rule. The sibling `stringMatch`
    // branches (Contains / StartsWith / EndsWith) reject empty patterns
    // for the same reason; the Regex path closes the symmetric door.
    if (op == Operator::Regex) {
        if (!m_compiledRegex || !m_compiledRegex->isValid()) {
            return false;
        }
        if (m_predicate.value.toString().isEmpty()) {
            return false;
        }
    }
    // A numeric field's value must be an integer. JSON's only numeric type is
    // double, so an authored `"value": 12.7` would otherwise be silently
    // truncated by `subject.toInt()` to 12 — a Pid 12.7 leaf would match pid
    // 12. Reject the leaf rather than accepting a value the user almost
    // certainly did not intend.
    //
    // And it must be a NUMBER at all. Evaluation reads it through
    // `value.toInt()`, which answers 0 for anything it cannot convert, so a
    // `"abc"`, `""`, `true` or `null` value would compare as 0 and
    // `ScreenWidth GreaterThan "abc"` would match every screen. The accepted
    // shapes are the integral and double variants and a string that parses
    // as an int in full (a hand-written `"2560"` keeps working).
    if (fieldIsNumeric(field)) {
        const int valueTypeId = m_predicate.value.metaType().id();
        const auto rejectNonNumeric = [this]() {
            qCWarning(lcRule) << "MatchExpression: rejecting numeric leaf with non-numeric value" << m_predicate.value
                              << "— numeric fields require an integer.";
            return false;
        };
        const auto rejectOutOfRange = [this]() {
            qCWarning(lcRule) << "MatchExpression: rejecting numeric leaf with out-of-range value" << m_predicate.value
                              << "— numeric fields require an integer within int range.";
            return false;
        };
        switch (valueTypeId) {
        case QMetaType::Int:
        case QMetaType::Double:
            break;
        case QMetaType::LongLong: {
            const qlonglong v = m_predicate.value.toLongLong();
            if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) {
                return rejectOutOfRange();
            }
            break;
        }
        case QMetaType::UInt:
        case QMetaType::ULongLong:
            if (m_predicate.value.toULongLong() > static_cast<qulonglong>(std::numeric_limits<int>::max())) {
                return rejectOutOfRange();
            }
            break;
        case QMetaType::QString: {
            // Parsed wider than int so a well-formed number outside int range
            // (within 64 bits) is reported as out of range rather than as not
            // a number.
            bool ok = false;
            const qlonglong v = m_predicate.value.toString().toLongLong(&ok);
            if (!ok) {
                return rejectNonNumeric();
            }
            if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) {
                return rejectOutOfRange();
            }
            break;
        }
        default:
            return rejectNonNumeric();
        }
        if (valueTypeId == QMetaType::Double) {
            const double d = m_predicate.value.toDouble();
            // Numeric leaves evaluate via subject.toInt() / value.toInt() (int),
            // so the value must be a finite, integer-valued number inside int
            // range. Reject non-finite or out-of-range values FIRST: casting
            // such a double to an integer is undefined behavior, and toInt()
            // would otherwise overflow at evaluation and match the wrong subject
            // (e.g. a value above INT_MAX collapsing to 0, which reads as "pid 0").
            if (!std::isfinite(d) || d < static_cast<double>(std::numeric_limits<int>::min())
                || d > static_cast<double>(std::numeric_limits<int>::max())) {
                return rejectOutOfRange();
            }
            // A bit-for-bit integer-valued double is fine (JSON has no int);
            // only a genuine fractional part is the authoring mistake (a Pid 12.7
            // leaf would otherwise match pid 12).
            if (d != std::trunc(d)) {
                qCWarning(lcRule) << "MatchExpression: rejecting numeric leaf with fractional value" << d
                                  << "— numeric fields require integer values.";
                return false;
            }
        }
    }
    return true;
}

// ── Evaluation ──────────────────────────────────────────────────────────

bool MatchExpression::evaluate(const WindowQuery& query) const
{
    // The process cannot evaluate an opaque leaf, and a None{} over it would
    // match everything, so the whole expression never matches.
    if (m_hasOpaque) {
        return false;
    }
    switch (m_kind) {
    case Kind::Leaf:
        return evaluateLeaf(query);
    case Kind::All:
        // Empty All{} is the always-true catch-all (fold identity for AND).
        for (const auto& child : m_children) {
            if (!child.evaluate(query)) {
                return false;
            }
        }
        return true;
    case Kind::Any:
        // Empty Any{} is always-false (fold identity for OR).
        for (const auto& child : m_children) {
            if (child.evaluate(query)) {
                return true;
            }
        }
        return false;
    case Kind::None:
        // None{} matches iff no child matches; empty None{} is always-true.
        for (const auto& child : m_children) {
            if (child.evaluate(query)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

bool MatchExpression::evaluateLeaf(const WindowQuery& query) const
{
    const Field field = m_predicate.field;
    const Operator op = m_predicate.op;
    const QVariant& value = m_predicate.value;

    // Fast path for built-in fields: read typed members directly from WindowQuery
    // without constructing an intermediate QVariant.
    if (isBuiltinField(field)) {
        const FieldType kind = kFieldTable[static_cast<int>(field)].type;
        switch (kind) {
        case FieldType::Bool: {
            if (op != Operator::Equals) {
                return false;
            }
            const std::optional<bool> subject = Detail::readBuiltinBool(query, field);
            return subject.has_value() && (*subject == value.toBool());
        }
        case FieldType::Int: {
            const std::optional<int> subject = Detail::readBuiltinInt(query, field);
            if (!subject) {
                return false;
            }
            const int lhs = *subject;
            const int rhs = value.toInt();
            switch (op) {
            case Operator::Equals:
                return lhs == rhs;
            case Operator::GreaterThan:
                return lhs > rhs;
            case Operator::LessThan:
                return lhs < rhs;
            default:
                return false;
            }
        }
        case FieldType::Enum: {
            if (op != Operator::Equals) {
                return false;
            }
            const std::optional<int> subject = Detail::readBuiltinInt(query, field);
            return subject.has_value() && (*subject == value.toInt());
        }
        case FieldType::String: {
            const QString* subject = Detail::readBuiltinString(query, field);
            if (!subject) {
                return false;
            }
            if (op == Operator::Regex) {
                if (!m_compiledRegex || !m_compiledRegex->isValid()) {
                    return false;
                }
                return m_compiledRegex->match(*subject).hasMatch();
            }
            return stringMatch(*subject, op, value.toString());
        }
        }
        return false;
    }

    const std::optional<QVariant> resolved = query.valueForField(field);
    // An absent attribute never matches, so window-property predicates stay
    // inert during windowless context resolution.
    if (!resolved) {
        return false;
    }
    const QVariant& subject = *resolved;
    const std::optional<FieldType> kind = fieldType(field);
    if (!kind) {
        return false;
    }
    switch (*kind) {
    case FieldType::Bool:
        return op == Operator::Equals && subject.toBool() == value.toBool();
    case FieldType::Int: {
        const int lhs = subject.toInt();
        const int rhs = value.toInt();
        switch (op) {
        case Operator::Equals:
            return lhs == rhs;
        case Operator::GreaterThan:
            return lhs > rhs;
        case Operator::LessThan:
            return lhs < rhs;
        default:
            return false;
        }
    }
    case FieldType::Enum:
        return op == Operator::Equals && subject.toInt() == value.toInt();
    case FieldType::String:
        if (op == Operator::Regex) {
            if (!m_compiledRegex || !m_compiledRegex->isValid()) {
                return false;
            }
            return m_compiledRegex->match(subject.toString()).hasMatch();
        }
        return stringMatch(subject.toString(), op, value.toString());
    }
    return false;
}

// ── Serialization ───────────────────────────────────────────────────────

QJsonObject MatchExpression::toJson() const
{
    if (isOpaque()) {
        return m_opaque;
    }
    QJsonObject o;
    switch (m_kind) {
    case Kind::Leaf:
        o.insert(kKeyField, fieldToString(m_predicate.field));
        o.insert(kKeyOp, operatorToString(m_predicate.op));
        o.insert(kKeyValue, QJsonValue::fromVariant(m_predicate.value));
        break;
    case Kind::All:
    case Kind::Any:
    case Kind::None: {
        QJsonArray arr;
        for (const auto& child : m_children) {
            arr.append(child.toJson());
        }
        const QLatin1StringView key = (m_kind == Kind::All) ? kKeyAll : (m_kind == Kind::Any) ? kKeyAny : kKeyNone;
        o.insert(key, arr);
        break;
    }
    }
    return o;
}

std::optional<MatchExpression> MatchExpression::fromJson(const QJsonObject& obj)
{
    auto parsed = parse(obj);
    if (!parsed) {
        qCWarning(lcRule).noquote() << "MatchExpression: dropping the expression:" << parsed.error();
        return std::nullopt;
    }
    return *std::move(parsed);
}

std::expected<MatchExpression, QString> MatchExpression::parse(const QJsonObject& obj)
{
    return parseAtDepth(obj, 0);
}

std::expected<MatchExpression, QString> MatchExpression::parseAtDepth(const QJsonObject& obj, int depth)
{
    // Hard cap on composite nesting. A hand-authored rule never approaches
    // 32 levels — only a malicious or corrupt store does. Reject the whole
    // expression before the recursion can blow the stack (the `kMaxFileBytes`
    // cap on the rule store does NOT protect against this: a few KB of
    // nested `{"all":[…]}` already exceeds any reasonable stack budget).
    if (depth > kMaxParseDepth) {
        return std::unexpected(RuleText::tr("match has too many levels"));
    }

    // Composite — exactly one of all/any/none must be present and an array.
    QList<QLatin1StringView> composites;
    for (const QLatin1StringView key : {kKeyAll, kKeyAny, kKeyNone}) {
        if (obj.contains(key)) {
            composites.append(key);
        }
    }
    if (composites.size() > 1) {
        return std::unexpected(
            RuleText::tr("%1 and %2 cannot be in the same place").arg(composites.at(0), composites.at(1)));
    }
    if (!composites.isEmpty()) {
        const QLatin1StringView key = composites.constFirst();
        // Strict-key discipline — a composite must not also carry leaf keys
        // (`field`/`op`/`value`). A hand-edited or stale-schema object like
        // `{"all":[…], "field":"appId"}` would otherwise silently behave as a
        // composite while the leaf keys are dropped — masking the authoring
        // mistake. RuleAction::parse uses the same strict-key shape; this
        // loader mirrors it.
        for (const QLatin1StringView leafKey : {kKeyField, kKeyOp, kKeyValue}) {
            if (obj.contains(leafKey)) {
                return std::unexpected(RuleText::tr("%1 and %2 cannot be in the same place").arg(key, leafKey));
            }
        }
        const QJsonValue body = obj.value(key);
        if (!body.isArray()) {
            return std::unexpected(RuleText::tr("%1 must be a list").arg(key));
        }
        QList<MatchExpression> children;
        for (const QJsonValue& v : body.toArray()) {
            if (!v.isObject()) {
                return std::unexpected(RuleText::tr("each entry of %1 must be between { and }").arg(key));
            }
            auto child = parseAtDepth(v.toObject(), depth + 1);
            if (!child) {
                return child;
            }
            children.append(*std::move(child));
        }
        return key == kKeyAll ? makeAll(children) : key == kKeyAny ? makeAny(children) : makeNone(children);
    }

    // Leaf — must carry a valid field + operator, and a value: every leaf
    // operator compares against one. An absent value must not become an empty
    // string or zero, which would produce a surprising "matches everything
    // with an empty attribute" rule.
    for (const QLatin1StringView key : {kKeyField, kKeyOp}) {
        if (obj.contains(key) && !obj.value(key).isString()) {
            return std::unexpected(RuleText::tr("%1 must be a text").arg(key));
        }
    }
    const QString fieldName = obj.value(kKeyField).toString();
    if (fieldName.isEmpty()) {
        return std::unexpected(RuleText::tr("field is missing in match"));
    }
    const QString opName = obj.value(kKeyOp).toString();
    if (opName.isEmpty()) {
        return std::unexpected(RuleText::tr("op is missing for the field \"%1\"").arg(fieldName));
    }
    const auto field = fieldFromString(fieldName);
    const auto op = operatorFromString(opName);
    if (!op) {
        return std::unexpected(RuleText::tr("the operator \"%1\" is unknown").arg(opName));
    }
    if (!obj.contains(kKeyValue)) {
        return std::unexpected(RuleText::tr("value is missing for the field \"%1\"").arg(fieldName));
    }
    // A field that this process does not know, with a known operator and a
    // value, is the field of a vocabulary that the process did not register.
    // Keep the leaf as it is, so a save writes it back, and let the expression
    // never match here (see the class doc).
    if (!field) {
        qCWarning(lcRule) << "Leaf match predicate names a field that is not registered — keeping it, it never"
                             " matches in this process. field:"
                          << fieldName;
        MatchExpression opaque;
        opaque.m_kind = Kind::Leaf;
        opaque.m_opaque = obj;
        opaque.m_hasOpaque = true;
        // No field id: a caller that reads predicate() anyway matches no field.
        opaque.m_predicate.field = static_cast<Field>(-1);
        return opaque;
    }
    MatchExpression leaf = makeLeaf(*field, *op, obj.value(kKeyValue).toVariant());
    if (!leaf.isValid()) {
        return std::unexpected(
            RuleText::tr("the operator or the value for the field \"%1\" is not possible").arg(fieldName));
    }
    return leaf;
}

bool MatchExpression::operator==(const MatchExpression& other) const
{
    if (m_kind != other.m_kind) {
        return false;
    }
    if (m_kind == Kind::Leaf) {
        return m_opaque == other.m_opaque && m_predicate == other.m_predicate;
    }
    return m_children == other.m_children;
}

} // namespace PhosphorRules
