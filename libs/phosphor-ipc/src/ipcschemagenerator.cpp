// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcSchemaGenerator.h>

#include "ipcrouterdetail.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1String>
#include <QMetaMethod>
#include <QMetaObject>
#include <QMetaType>
#include <QObject>

#include <algorithm>

namespace PhosphorIpc::IpcSchemaGenerator {

namespace {

// JSON Schema fragment for an unknown / unregistered QMetaType. No
// "type" constraint (the CLI accepts any value); only a description
// surfaces the C++ type name so callers can correlate the schema
// to the source. Shared between the parameter / return-type paths
// so both branches emit the identical shape if a future tweak
// (e.g. adding a "x-meta-type" extension) lands.
QJsonObject customTypeDescription(const char* typeName)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("description"),
               QStringLiteral("custom QMetaType: %1").arg(QLatin1String(typeName ? typeName : "<unknown>")));
    return obj;
}

// Map a QMetaType ID to a JSON Schema fragment. Per IpcSchemaGenerator.h's
// documented table. Unknown / custom types degrade to a
// {"description": "custom QMetaType: <typename>"} fragment without a
// "type" constraint; the CLI will accept any value and let the server
// decide.
QJsonObject typeToSchema(int metaTypeId)
{
    QJsonObject obj;
    switch (metaTypeId) {
    case QMetaType::Bool:
        obj.insert(QStringLiteral("type"), QStringLiteral("boolean"));
        return obj;
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::Long:
    case QMetaType::ULong:
    case QMetaType::Short:
    case QMetaType::UShort:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Char:
    case QMetaType::SChar:
    case QMetaType::UChar:
        // A char is an integer on the wire, as in variantToJson and in the
        // router's conversion of an argument.
        obj.insert(QStringLiteral("type"), QStringLiteral("integer"));
        return obj;
    case QMetaType::Double:
    case QMetaType::Float:
    case QMetaType::Float16:
        obj.insert(QStringLiteral("type"), QStringLiteral("number"));
        return obj;
    case QMetaType::QString:
        obj.insert(QStringLiteral("type"), QStringLiteral("string"));
        return obj;
    case QMetaType::QStringList: {
        obj.insert(QStringLiteral("type"), QStringLiteral("array"));
        QJsonObject items;
        items.insert(QStringLiteral("type"), QStringLiteral("string"));
        obj.insert(QStringLiteral("items"), items);
        return obj;
    }
    case QMetaType::QVariantList:
    case QMetaType::QJsonArray:
        obj.insert(QStringLiteral("type"), QStringLiteral("array"));
        return obj;
    case QMetaType::QVariantMap:
    case QMetaType::QJsonObject:
        obj.insert(QStringLiteral("type"), QStringLiteral("object"));
        return obj;
    case QMetaType::QVariant:
    case QMetaType::QJsonValue:
        // No type constraint, accept any JSON shape.
        return obj;
    case QMetaType::Void:
        // Caller (return-type path) checks this and omits the
        // "returns" field entirely.
        return obj;
    default:
        return customTypeDescription(QMetaType(metaTypeId).name());
    }
}

// The entry of `table` that has the name, or null.
template<typename Info>
const Info* findInfo(const QList<Info>& table, const QString& name)
{
    const auto it = std::find_if(table.cbegin(), table.cend(), [&name](const Info& info) {
        return info.name == name;
    });
    return it == table.cend() ? nullptr : &*it;
}

void insertText(QJsonObject& object, const QString& key, const QString& text)
{
    if (!text.isEmpty()) {
        object.insert(key, text);
    }
}

// Adds the type of the table to a fragment whose declaration names none.
void insertType(QJsonObject& schema, const QString& type)
{
    if (!schema.contains(QStringLiteral("type"))) {
        insertText(schema, QStringLiteral("type"), type);
    }
}

// Adds the allowed values and the range of an argument.
void insertLimits(QJsonObject& schema, const IpcArgumentInfo& info)
{
    if (!info.allowedValues.isEmpty()) {
        schema.insert(QStringLiteral("enum"), info.allowedValues);
    }
    if (info.minimum) {
        schema.insert(QStringLiteral("minimum"), *info.minimum);
    }
    if (info.maximum) {
        schema.insert(QStringLiteral("maximum"), *info.maximum);
    }
}

// Adds what the table says about an argument to its fragment.
void describeArgument(QJsonObject& param, const IpcArgumentInfo& info)
{
    insertType(param, info.type);
    insertText(param, QStringLiteral("description"), info.description);
    insertText(param, QStringLiteral("unit"), info.unit);
    if (!info.defaultValue.isUndefined()) {
        param.insert(QStringLiteral("default"), info.defaultValue);
    }
    if (param.value(QStringLiteral("type")) != QLatin1String("array")) {
        insertLimits(param, info);
        return;
    }
    QJsonObject items = param.value(QStringLiteral("items")).toObject();
    insertLimits(items, info);
    if (!items.isEmpty()) {
        param.insert(QStringLiteral("items"), items);
    }
}

QString lockClassName(IpcLockClass lockClass)
{
    switch (lockClass) {
    case IpcLockClass::Refused:
        return QStringLiteral("refused");
    case IpcLockClass::Reduced:
        return QStringLiteral("reduced");
    case IpcLockClass::Allowed:
        return QStringLiteral("allowed");
    }
    return {};
}

// Adds what the table says about the result to `returns`.
void describeResult(QJsonObject& returns, const IpcResultInfo& info)
{
    insertType(returns, info.type);
    insertText(returns, QStringLiteral("description"), info.description);
    if (info.fields.isEmpty()) {
        return;
    }
    QJsonArray fields;
    for (const IpcResultField& field : info.fields) {
        QJsonObject object{{QStringLiteral("name"), field.name}};
        insertText(object, QStringLiteral("description"), field.description);
        insertText(object, QStringLiteral("type"), field.type);
        insertText(object, QStringLiteral("unit"), field.unit);
        if (field.isPrivate) {
            object.insert(QStringLiteral("private"), true);
        }
        fields.append(object);
    }
    returns.insert(QStringLiteral("fields"), fields);
}

// Adds what the table says about a function, its arguments aside.
void describeFunction(QJsonObject& entry, const IpcFunctionInfo& info)
{
    insertText(entry, QStringLiteral("description"), info.description);
    if (info.lockClass) {
        entry.insert(QStringLiteral("lockClass"), lockClassName(*info.lockClass));
    }
    if (info.timeoutMs > 0) {
        entry.insert(QStringLiteral("timeoutMs"), info.timeoutMs);
    }
    if (info.effect) {
        entry.insert(QStringLiteral("effect"),
                     *info.effect == IpcEffect::Saved ? QStringLiteral("saved") : QStringLiteral("temporary"));
    }
    if (!info.errors.isEmpty()) {
        QJsonArray errors;
        for (const IpcErrorInfo& error : info.errors) {
            QJsonObject object{{QStringLiteral("code"), error.code}};
            insertText(object, QStringLiteral("description"), error.description);
            errors.append(object);
        }
        entry.insert(QStringLiteral("errors"), errors);
    }
    // An untyped QML function has an empty "returns", which stays.
    QJsonObject returns = entry.value(QStringLiteral("returns")).toObject();
    describeResult(returns, info.result);
    if (!returns.isEmpty()) {
        entry.insert(QStringLiteral("returns"), returns);
    }
}

// Qt sees a default argument as one more method for each number of
// arguments (QMetaMethod::Cloned), right after the full one, which is the
// last in `entries`. Marks the parameters that the clone leaves out.
void markOptional(QJsonArray& entries, const QMetaMethod& clone)
{
    QJsonObject entry = entries.last().toObject();
    QJsonArray params = entry.value(QStringLiteral("params")).toArray();
    for (int i = clone.parameterCount(); i < params.size(); ++i) {
        QJsonObject param = params.at(i).toObject();
        param.insert(QStringLiteral("optional"), true);
        params.replace(i, param);
    }
    entry.insert(QStringLiteral("params"), params);
    entries.replace(entries.size() - 1, entry);
}

QJsonObject describeMethod(const QMetaMethod& m, const QList<IpcArgumentInfo>& arguments)
{
    QJsonObject entry;
    entry.insert(QStringLiteral("name"), QString::fromUtf8(m.name()));

    QJsonArray params;
    const QList<QByteArray> paramNames = m.parameterNames();
    for (int i = 0; i < m.parameterCount(); ++i) {
        QJsonObject p = typeToSchema(m.parameterType(i));
        if (i < paramNames.size() && !paramNames.at(i).isEmpty()) {
            const QString name = QString::fromUtf8(paramNames.at(i));
            p.insert(QStringLiteral("name"), name);
            if (const IpcArgumentInfo* info = findInfo(arguments, name)) {
                describeArgument(p, *info);
            }
        }
        params.append(p);
    }
    entry.insert(QStringLiteral("params"), params);
    return entry;
}

} // namespace

QJsonObject schemaFor(const QString& targetName, const QObject* object, const QList<IpcFunctionInfo>& functionTable,
                      const QList<IpcEventInfo>& eventTable)
{
    QJsonObject root;
    root.insert(QStringLiteral("target"), targetName);
    QJsonArray functions;
    QJsonArray signals_;
    if (!object) {
        root.insert(QStringLiteral("functions"), functions);
        root.insert(QStringLiteral("signals"), signals_);
        return root;
    }
    const QMetaObject* meta = object->metaObject();
    // Single source of truth for the introspection floor: the
    // detail::firstUserMethodIndex helper is the same one the
    // router uses in IpcRouter::ensureTargetCache. Keeping the
    // schema and dispatcher in lockstep prevents the wire-leak
    // where a remote client could invoke or subscribe to a method
    // that wasn't advertised in the schema (notably
    // IpcTarget::emitEvent and IpcTarget::targetChanged, which are
    // wrapper-internal and not part of the user-declared surface).
    const int firstUserMethod = detail::firstUserMethodIndex(object);
    for (int i = firstUserMethod; i < meta->methodCount(); ++i) {
        const QMetaMethod m = meta->method(i);
        // Filter to Public-access methods/signals: protected/private
        // Q_INVOKABLE methods are subclass-only by convention;
        // exposing them on the wire defeats that. Matches the
        // IpcRouter::ensureTargetCache filter so the schema
        // never advertises what the router would refuse to dispatch.
        if (m.access() != QMetaMethod::Public) {
            continue;
        }
        const bool isClone = (m.attributes() & QMetaMethod::Cloned) != 0;
        const QString name = QString::fromUtf8(m.name());
        if (m.methodType() == QMetaMethod::Signal) {
            if (isClone) {
                markOptional(signals_, m);
                continue;
            }
            const IpcEventInfo* info = findInfo(eventTable, name);
            QJsonObject entry = describeMethod(m, info ? info->arguments : QList<IpcArgumentInfo>{});
            if (info) {
                insertText(entry, QStringLiteral("description"), info->description);
                insertText(entry, QStringLiteral("query"), info->query);
            }
            signals_.append(entry);
            continue;
        }
        // Q_INVOKABLE methods + public slots both surface here. A method
        // that a nearer class hides is left out, as the router does not
        // call it: the schema then lists each callable function once.
        if (m.methodType() == QMetaMethod::Method || m.methodType() == QMetaMethod::Slot) {
            if (detail::isHiddenMethod(meta, m)) {
                continue;
            }
            // The full method of a clone is hidden with it, or neither is.
            if (isClone) {
                markOptional(functions, m);
                continue;
            }
            const IpcFunctionInfo* info = findInfo(functionTable, name);
            QJsonObject entry = describeMethod(m, info ? info->arguments : QList<IpcArgumentInfo>{});
            const int retType = m.returnMetaType().id();
            if (retType == QMetaType::Void) {
                // Pure void return: omit "returns" entirely.
            } else if (retType == QMetaType::UnknownType) {
                // Unregistered metatype: emit the same custom-type
                // description shape the param path uses, surfacing
                // the typeName so the CLI knows the method returns
                // *something* even if the type is opaque on the wire.
                // Omitting "returns" would mislead callers into
                // thinking the method is void.
                const QByteArray typeName = m.typeName();
                entry.insert(QStringLiteral("returns"),
                             customTypeDescription(typeName.isEmpty() ? nullptr : typeName.constData()));
            } else {
                entry.insert(QStringLiteral("returns"), typeToSchema(retType));
            }
            if (info) {
                describeFunction(entry, *info);
            }
            functions.append(entry);
        }
    }
    root.insert(QStringLiteral("functions"), functions);
    root.insert(QStringLiteral("signals"), signals_);
    return root;
}

} // namespace PhosphorIpc::IpcSchemaGenerator
