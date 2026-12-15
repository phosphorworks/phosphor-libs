// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QVariant>

#include <optional>

#include "MatchTypes.h"
#include "phosphorrules_export.h"

// The built-in fields are the window and context attributes that every window
// manager has. A consumer adds the terms of its own domain as registered
// fields, at the composition root of each process, before any rule loads.

namespace PhosphorRules {

/**
 * @brief One registered match field, described as data.
 *
 * A registered field behaves as a built-in one: a leaf names it by its wire
 * string, the classifier functions of MatchTypes.h answer for it, and a
 * WindowQuery carries its value in WindowQuery::registeredValues.
 */
struct PHOSPHORRULES_EXPORT FieldDefinition
{
    /// The id, at or above FirstRegisteredField. The registrant picks it, so
    /// that it can name the field as a compile-time constant.
    Field field{FirstRegisteredField};
    /// The wire string that a leaf writes in its `field` key. Compared
    /// without regard to case, like the built-in wire strings.
    QString wire{};
    FieldType type = FieldType::String;
    FieldSource source = FieldSource::Window;
    /// The operators that a leaf on this field can use. Empty gives the
    /// operators of the value kind (see operatorsFor).
    QList<Operator> operators{};
    /// The value that a query reads when it carries no value for this field.
    /// An invalid QVariant (the default) makes the field absent there, so a
    /// positive leaf on it is false. A context field that is always present,
    /// with an empty string while it is unknown, sets an empty string.
    QVariant defaultValue{};
    /// A UI hint for the editor of a leaf, as ParamSchema::kind is for an
    /// action param. This library does not read it. Empty for the plain editor
    /// of the value kind.
    QString kind{};
    /// The closed vocabulary of a string field, for a picker. Empty for an
    /// open one. This library does not check a leaf's value against it.
    QStringList enumWireValues{};
};

/**
 * @brief Process-wide registry of match fields.
 *
 * The registry starts empty: this library registers no field. The owner of a
 * vocabulary registers its fields at the composition root of each process,
 * before any rule loads. A leaf on a field that the process did not register
 * is kept as it is, with a warning, and written back unchanged, but its
 * expression never matches (see MatchExpression::isOpaque).
 *
 * The registry is not synchronized. Register and unregister fields before the
 * threads that evaluate rules start, as with ActionRegistry.
 */
class PHOSPHORRULES_EXPORT FieldRegistry
{
public:
    /// The shared process-wide registry. It is empty until a consumer
    /// registers its fields.
    static FieldRegistry& instance();

    /// Register @p definition, or replace the definition with the same id.
    /// Returns false, and registers nothing, when the id is below
    /// FirstRegisteredField, the wire string is empty, or the wire string is
    /// the wire string of a built-in field or of another registered id.
    bool registerField(const FieldDefinition& definition);

    /// Remove the field @p field. Returns true if it was registered.
    bool unregisterField(Field field);

    /// True if @p field is a registered field.
    bool isRegistered(Field field) const;

    /// The definition of the registered field @p field, or nullopt.
    std::optional<FieldDefinition> definition(Field field) const;

    /// The registered field whose wire string is @p wire, compared without
    /// regard to case, or nullopt. Built-in fields are not searched: see
    /// fieldFromString.
    std::optional<Field> fieldForWire(QStringView wire) const;

    /// Every registered field, in id order.
    QList<Field> registeredFields() const;

    /// The definition of the registered field @p field, or nullptr. The
    /// pointer is valid until the next registration change. The evaluator's
    /// hot path reads it so that it does not copy the definition.
    const FieldDefinition* find(Field field) const;

    /// Every Window-sourced field, built-in and registered. See the free
    /// function windowSourcedFields(), which returns this set.
    const QSet<Field>& windowSourcedFields() const;

    /// Monotonic revision bumped whenever a field is registered or unregistered.
    quint64 revision() const noexcept
    {
        return m_revision;
    }

private:
    FieldRegistry();

    QHash<Field, FieldDefinition> m_definitions;
    QHash<QString, Field> m_byWire; ///< lowercased wire string to id
    QSet<Field> m_windowSourced; ///< built-in and registered Window-sourced fields
    quint64 m_revision = 0;
};

} // namespace PhosphorRules
