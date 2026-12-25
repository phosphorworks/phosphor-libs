// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonDocument>
#include <QString>

// Makes text of the server safe to print. It needs QtCore alone, so that the
// build tool phosphor-ipc-reference compiles it too.
namespace PhosphorIpcCli {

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

} // namespace PhosphorIpcCli
