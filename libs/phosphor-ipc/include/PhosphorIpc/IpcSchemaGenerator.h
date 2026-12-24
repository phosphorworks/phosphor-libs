// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/phosphoripccore_export.h>

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QtCore/qtmetamacros.h>

QT_BEGIN_NAMESPACE
class QObject;
QT_END_NAMESPACE

namespace PhosphorIpc {

// QMetaObject → JSON Schema. Walks the target QObject's metaobject
// and emits a per-target schema document:
//
//   {
//     "target": "<name>",
//     "functions": [
//       {"name": "fn", "params": [{"name":"x","type":"integer"}], "returns": {"type":"string"}}
//     ],
//     "signals": [
//       {"name": "sigName", "params": [{"name":"y","type":"number"}]}
//     ]
//   }
//
// Type mapping (QMetaType ID → JSON Schema):
//   - Int / UInt / Long / ULong / LongLong / ULongLong
//     / Short / UShort / Char / SChar / UChar            → {"type":"integer"}
//   - Double / Float / Float16                           → {"type":"number"}
//   - Bool                                               → {"type":"boolean"}
//   - QString                                            → {"type":"string"}
//   - QStringList                                        → {"type":"array","items":{"type":"string"}}
//   - QVariantList / QJsonArray                          → {"type":"array"}
//   - QVariantMap / QJsonObject                          → {"type":"object"}
//   - QVariant / QJsonValue (any value)                  → {}
//   - Void (return only)                                 → "returns" omitted
//   - Unknown / custom                                   → {"description":"custom QMetaType: <name>"}
//
// A parameter carries its fragment's members next to its "name". An
// untyped parameter of a QML function is a QVariant.
//
// A parameter with a C++ default argument has "optional": true. A call can
// leave it out, together with those after it. The function is in the list
// one time, although Qt sees one method for each number of arguments.
//
// The tables of the target (IpcAccess.h) add these members:
//   - A function and an event: "description".
//   - An event: "query", the function that returns the state that the event
//     tells about.
//   - A function: "lockClass" ("refused", "reduced", "allowed"),
//     "timeoutMs", "effect" ("saved", "temporary"), and "errors", a list of
//     {"code", "description"}.
//   - A parameter: "description", "default", "enum", "minimum", "maximum"
//     and "unit". The "enum" and the range of an array are in its "items".
//     Also "type", where the declaration names none.
//   - "returns": "description", "type" where the declaration names none, and
//     "fields", a list of {"name", "description", "type", "unit",
//     "private": true}. A function that returns nothing, because it defers its reply, has "returns" when the
//     table describes a result.
// A member that the table does not give is absent. An entry for a name that
// the target does not have adds nothing.
//
// The CLI (phosphorctl) uses this schema for argument validation
// before sending a call request. Server side, the schema lets
// `phosphorctl schema <target>` describe the surface without
// requiring documentation maintained out of band.
namespace IpcSchemaGenerator {

[[nodiscard]] PHOSPHORIPCCORE_EXPORT QJsonObject schemaFor(const QString& targetName, const QObject* object,
                                                           const QList<IpcFunctionInfo>& functions = {},
                                                           const QList<IpcEventInfo>& events = {});

} // namespace IpcSchemaGenerator

} // namespace PhosphorIpc
