// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <optional>

namespace PhosphorIpcCli {

// How a subcommand prints what the server gives.
struct Output
{
    // JSON on one line.
    bool compact = false;
    // Nothing on stdout. Errors still go to stderr.
    bool quiet = false;
    // The names and the indexes that lead to a part of the value. Empty: all
    // of it.
    QStringList field = {};
};

// Takes --compact, --quiet and --field PATH before a `--` out of `words` and
// adds them to `output`. False when one is wrong, and `*error` tells why.
[[nodiscard]] bool stripOutputFlags(QStringList& words, Output* output, QString* error);

// The part of `value` that `path` leads to, or nothing.
[[nodiscard]] std::optional<QJsonValue> valueAt(const QJsonValue& value, const QStringList& path);

// Writes what `out`, a stream on stdout, holds. False when stdout takes no
// more: the disk is full, or the reader of the pipe is gone. In the second case
// SIGPIPE can also end the program here, unless Qt or the parent process
// ignores it.
[[nodiscard]] bool isWritten(QTextStream& out);

// Tells that stdout takes no more, and returns the exit code.
[[nodiscard]] int failOutput(const QString& command);

// Prints the result of a call, or the part of it that `output` names. An
// object or an array is JSON, a string has no quotes, and null prints
// nothing. Returns the exit code: a part that is not there and a stdout that
// takes no more are errors, with a message that starts with `command`.
[[nodiscard]] int printResult(const QJsonValue& result, const Output& output, const QString& command);

// Prints an event, or the part of it that `output` names, on exactly one
// line. An event without that part prints nothing. False when stdout takes no
// more. The caller then tells it.
[[nodiscard]] bool printEvent(const QJsonObject& event, const Output& output);

} // namespace PhosphorIpcCli
