// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QStringList>
#include <QTextStream>

#include <span>

// What the program takes on its command line, for the usage text and for the
// reference pages. It needs QtCore alone.
namespace PhosphorIpcCli {

struct Subcommand
{
    const char* name;
    // For a completion.
    const char* description;
};
// The generic subcommands, in the order of the usage text.
[[nodiscard]] std::span<const Subcommand> subcommands();

// One subcommand or one option.
struct UsageEntry
{
    const char* syntax;
    const char* text;
    // The subcommand that the entry belongs to. A program that does not have
    // it leaves the entry out. Null: every program has the entry.
    const char* subcommand = nullptr;
};

struct UsageGroup
{
    const char* title;
    std::span<const UsageEntry> entries;
};

struct ExitCodeEntry
{
    int code;
    const char* text;
};

// What "TARGET FUNCTION" does.
[[nodiscard]] const char* usageOfCall();
[[nodiscard]] std::span<const UsageEntry> usageOfSubcommands();
[[nodiscard]] std::span<const UsageGroup> usageOfOptions();
[[nodiscard]] std::span<const ExitCodeEntry> usageOfExitCodes();

[[nodiscard]] bool isEnabled(const UsageEntry& entry, const QStringList& disabledCommands);

void printUsage(const Program& program, QTextStream& out);

} // namespace PhosphorIpcCli
