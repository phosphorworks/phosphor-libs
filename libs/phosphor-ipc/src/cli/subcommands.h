// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "client.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace PhosphorIpcCli {

// The exit codes. A program with exit codes of its own uses the same ones, so
// that it can run these subcommands with no change to its codes.
inline constexpr int ExitSuccess = 0;
// An error from the server (NO_SUCH_TARGET...), a connection that ended after
// the request went out, or a setup failure such as the signal handlers.
inline constexpr int ExitError = 1;
inline constexpr int ExitUsage = 2;
// No socket or no connection. The call did not go out, so a caller can
// safely do something else instead.
inline constexpr int ExitNoConnection = 3;
// No answer in time, also to the request for the schema. The call can still
// run.
inline constexpr int ExitTimeout = 4;

// Strip `--socket PATH` / `--socket=PATH` / `-s PATH` from the
// passed-in arg list, up to a `--`, and return the resolved path (or
// empty if no flag was supplied). Called for the words before and after
// the subcommand, so that `<program> --socket /x call ...` AND
// `<program> call ... --socket /x` both work.
//
// On usage error (`--socket` with no following value, or
// `--socket=` with an empty value), populates `*errorMessage` (if
// non-null) and returns a sentinel "" with `args` left in a
// partially-consumed state — callers detect the error by checking
// errorMessage and bailing out rather than treating the dangling
// `--socket` as a positional argument.
[[nodiscard]] QString stripSocketFlag(QStringList& args, QString* errorMessage = nullptr);

// The name of the running program, for messages: the one that runCommand()
// got, else the application name (Program::name).
[[nodiscard]] QString programName();
void setProgramName(const QString& name);

// Sanitize a server-supplied string for safe stdout printing.
// Server-side targets may return / broadcast strings that originated
// from untrusted sources (window titles, app-ids, user input
// reflected back). Writing those raw to a terminal would allow
// ANSI escape injection (cursor moves, OSC title rewrites, screen
// clears). Replaces control characters (0x00-0x1F, and 0x7F-0x9F, which
// hold the one-character forms of the same sequences) except '\t' and
// '\n' with their `\xNN` two-digit hex escape, preserving
// the visible text payload while neutralizing the terminal-attack
// vector. Use this for multi-line text contexts (raw string
// results, broadcast payloads) where newlines are semantically OK.
[[nodiscard]] QString sanitiseForTerminal(const QString& s);

// Strict single-line variant: also escapes '\n', '\r', and '\t' so
// a server-supplied string can't break out of a one-line stderr
// diagnostic. Used in `<program> <sub>: <code>: <message>`-style
// error reporting, where a newline in `message` would visually
// split the error across what looks like two log entries.
[[nodiscard]] QString sanitiseForSingleLine(const QString& s);

// JSON as text for the terminal. JSON escapes 0x00-0x1F by itself, and this
// also escapes 0x7F-0x9F, in the form of JSON, so the data is the same.
// Compact has no newline at its end, and Indented has one.
[[nodiscard]] QString jsonForTerminal(const QJsonDocument& json, QJsonDocument::JsonFormat format);

// Each writes one line to stderr, `<program> <command>: <message>`, and
// returns the exit code. The text can hold words of the user or the server:
// the functions make it safe.
[[nodiscard]] int failUsage(const QString& command, const QString& message);
[[nodiscard]] int failClient(const QString& command, const Client& client);
// For an error frame of the server: code, message and detail.
int printServerError(const QString& command, const QJsonObject& error);

// Whether the frame is an error.
[[nodiscard]] bool isErrorFrame(const QJsonObject& frame);

// "target.name", split at the last dot. False when a part is empty, and
// for an option, which can hold a dot too.
[[nodiscard]] bool splitDotted(const QString& word, QString* target, QString* name);

// Subcommand entry points. Each takes the words after the subcommand,
// without --socket, and the resolved socket path. Returns the process exit
// code, one of those above.
[[nodiscard]] int runCall(const QStringList& args, const QString& socketPath);
[[nodiscard]] int runList(const QStringList& args, const QString& socketPath);
[[nodiscard]] int runSchema(const QStringList& args, const QString& socketPath);
[[nodiscard]] int runSubscribe(const QStringList& args, const QString& socketPath);
// Calls target.fn, with the words after it. runCall() and the short form
// `<program> TARGET FUNCTION` use it.
[[nodiscard]] int callFunction(const QString& target, const QString& fn, const QStringList& words,
                               const QString& socketPath);

} // namespace PhosphorIpcCli
