// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>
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

// Each writes one part of the help. The text of the server is safe for a
// terminal. `program` is the name of the running program.
void writeTarget(QTextStream& out, const QString& target, const QJsonObject& schema);
void writeFunction(QTextStream& out, const QString& target, const QJsonObject& function);
void writeEvent(QTextStream& out, const QString& program, const QString& target, const QJsonObject& event);

} // namespace PhosphorIpcCli
