// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/FieldRegistry.h>

#include <algorithm>

#include "rulelogging.h"

namespace PhosphorRules {

// ── FieldRegistry ───────────────────────────────────────────────────────

FieldRegistry::FieldRegistry()
{
    for (const FieldDescriptor& d : kFieldTable) {
        if (d.source == FieldSource::Window) {
            m_windowSourced.insert(d.field);
        }
    }
}

FieldRegistry& FieldRegistry::instance()
{
    static FieldRegistry registry;
    return registry;
}

bool FieldRegistry::registerField(const FieldDefinition& definition)
{
    if (static_cast<int>(definition.field) < FirstRegisteredField) {
        qCWarning(lcRule) << "FieldRegistry: refusing field" << definition.wire << "with id"
                          << static_cast<int>(definition.field) << "below" << FirstRegisteredField;
        return false;
    }
    if (definition.wire.isEmpty()) {
        qCWarning(lcRule) << "FieldRegistry: refusing field id" << static_cast<int>(definition.field)
                          << "with no wire string";
        return false;
    }
    for (const FieldDescriptor& builtin : kFieldTable) {
        if (definition.wire.compare(builtin.wire, Qt::CaseInsensitive) == 0) {
            qCWarning(lcRule) << "FieldRegistry: refusing field" << definition.wire
                              << "— the wire string of a built-in field";
            return false;
        }
    }
    const QString key = definition.wire.toLower();
    const auto existing = m_byWire.constFind(key);
    if (existing != m_byWire.constEnd() && *existing != definition.field) {
        qCWarning(lcRule) << "FieldRegistry: refusing field" << definition.wire << "with id"
                          << static_cast<int>(definition.field) << "— id" << static_cast<int>(*existing)
                          << "has that wire string";
        return false;
    }
    // A replaced definition can change its wire string: drop the old one.
    const auto previous = m_definitions.constFind(definition.field);
    if (previous != m_definitions.constEnd()) {
        m_byWire.remove(previous->wire.toLower());
    }
    m_definitions.insert(definition.field, definition);
    m_byWire.insert(key, definition.field);
    if (definition.source == FieldSource::Window) {
        m_windowSourced.insert(definition.field);
    } else {
        m_windowSourced.remove(definition.field);
    }
    ++m_revision;
    return true;
}

bool FieldRegistry::unregisterField(Field field)
{
    const auto it = m_definitions.constFind(field);
    if (it == m_definitions.constEnd()) {
        return false;
    }
    m_byWire.remove(it->wire.toLower());
    m_windowSourced.remove(field);
    m_definitions.erase(it);
    ++m_revision;
    return true;
}

bool FieldRegistry::isRegistered(Field field) const
{
    return m_definitions.contains(field);
}

std::optional<FieldDefinition> FieldRegistry::definition(Field field) const
{
    const auto it = m_definitions.constFind(field);
    if (it == m_definitions.constEnd()) {
        return std::nullopt;
    }
    return *it;
}

const FieldDefinition* FieldRegistry::find(Field field) const
{
    const auto it = m_definitions.constFind(field);
    return it == m_definitions.constEnd() ? nullptr : &*it;
}

std::optional<Field> FieldRegistry::fieldForWire(QStringView wire) const
{
    const auto it = m_byWire.constFind(wire.toString().toLower());
    if (it == m_byWire.constEnd()) {
        return std::nullopt;
    }
    return *it;
}

const QSet<Field>& FieldRegistry::windowSourcedFields() const
{
    return m_windowSourced;
}

QList<Field> FieldRegistry::registeredFields() const
{
    QList<Field> out = m_definitions.keys();
    std::sort(out.begin(), out.end(), [](Field a, Field b) {
        return static_cast<int>(a) < static_cast<int>(b);
    });
    return out;
}

// ── Classifier functions ────────────────────────────────────────────────

QString fieldToString(Field field)
{
    if (isBuiltinField(field)) {
        return QString(kFieldTable[static_cast<int>(field)].wire);
    }
    if (const FieldDefinition* d = FieldRegistry::instance().find(field)) {
        return d->wire;
    }
    return QString();
}

std::optional<Field> fieldFromString(QStringView s)
{
    for (const FieldDescriptor& d : kFieldTable) {
        if (s.compare(d.wire, Qt::CaseInsensitive) == 0) {
            return d.field;
        }
    }
    return FieldRegistry::instance().fieldForWire(s);
}

std::optional<FieldType> fieldType(Field field)
{
    if (isBuiltinField(field)) {
        return kFieldTable[static_cast<int>(field)].type;
    }
    if (const FieldDefinition* d = FieldRegistry::instance().find(field)) {
        return d->type;
    }
    return std::nullopt;
}

bool fieldIsString(Field field)
{
    return fieldType(field) == FieldType::String;
}

bool fieldIsNumeric(Field field)
{
    return fieldType(field) == FieldType::Int;
}

bool fieldIsBool(Field field)
{
    return fieldType(field) == FieldType::Bool;
}

bool fieldIsContext(Field field)
{
    if (isBuiltinField(field)) {
        return kFieldTable[static_cast<int>(field)].source == FieldSource::Context;
    }
    const FieldDefinition* d = FieldRegistry::instance().find(field);
    return d && d->source == FieldSource::Context;
}

bool fieldIsKnown(Field field)
{
    return isBuiltinField(field) || FieldRegistry::instance().isRegistered(field);
}

QList<Operator> operatorsFor(Field field)
{
    const FieldDefinition* registered = isBuiltinField(field) ? nullptr : FieldRegistry::instance().find(field);
    if (registered && !registered->operators.isEmpty()) {
        return registered->operators;
    }
    const std::optional<FieldType> type = fieldType(field);
    if (!type) {
        return {};
    }
    switch (*type) {
    case FieldType::String: {
        QList<Operator> ops{Operator::Equals, Operator::Contains, Operator::StartsWith, Operator::EndsWith,
                            Operator::Regex};
        if (field == Field::AppId) {
            ops.append(Operator::AppIdMatches);
        }
        return ops;
    }
    case FieldType::Int:
        return {Operator::Equals, Operator::GreaterThan, Operator::LessThan};
    case FieldType::Bool:
    case FieldType::Enum:
        return {Operator::Equals};
    }
    return {};
}

QList<Field> allFields()
{
    QList<Field> out;
    out.reserve(BuiltinFieldCount);
    for (const FieldDescriptor& d : kFieldTable) {
        out.append(d.field);
    }
    out.append(FieldRegistry::instance().registeredFields());
    return out;
}

const QSet<Field>& windowSourcedFields()
{
    return FieldRegistry::instance().windowSourcedFields();
}

} // namespace PhosphorRules
