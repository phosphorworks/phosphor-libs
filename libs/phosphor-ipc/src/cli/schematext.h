// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>
#include <QStringList>
#include <QTextStream>

// What a schema (PhosphorIpc::IpcSchemaGenerator) says, as text for people.
namespace PhosphorIpcCli {

// The entries of a list of the schema ("functions" or "signals") with the
// name, one for each overload.
[[nodiscard]] QJsonArray entriesNamed(const QJsonObject& schema, QLatin1StringView list, const QString& name);

// Whether a call can leave the parameter out.
[[nodiscard]] bool canLeaveOut(const QJsonObject& param);

// A function or an event with its parameters, as a call takes them:
// "setScale <output> <scale> [save]". It can hold control characters.
[[nodiscard]] QString signature(const QJsonObject& entry);

// The value as a word of the command line: text without quotes, else JSON.
[[nodiscard]] QString valueWord(const QJsonValue& value);

// The text of a member on one line, safe for a terminal.
[[nodiscard]] QString textOf(const QJsonObject& object, const char* key);
// The name of a function, an event, an argument or a field. "?" without one.
[[nodiscard]] QString nameOf(const QJsonObject& object);
// "string", "array of string" or "any value".
[[nodiscard]] QString typeText(const QJsonObject& schema);
// What the schema says about an argument or a field, its name and its
// description aside: "integer in px; from 1 to 9; default 4".
[[nodiscard]] QString paramFacts(const QJsonObject& param);
// A sentence each for the effect, the lock class and the time of a function.
[[nodiscard]] QStringList functionNotes(const QJsonObject& function);

// Each writes one part of the help. The text of the server is safe for a
// terminal. `program` is the name of the running program.
void writeTarget(QTextStream& out, const QString& target, const QJsonObject& schema);
void writeFunction(QTextStream& out, const QString& target, const QJsonObject& function);
void writeEvent(QTextStream& out, const QString& program, const QString& target, const QJsonObject& event);

} // namespace PhosphorIpcCli
