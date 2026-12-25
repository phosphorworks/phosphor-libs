// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "usage.h"

#include <QLatin1Char>
#include <QLatin1String>
#include <QList>
#include <QString>

#include <algorithm>
#include <iterator>
#include <utility>

namespace PhosphorIpcCli {

namespace {

constexpr Subcommand Subcommands[] = {
    {"call", "call a function of a target"},
    {"list", "list the targets"},
    {"schema", "print the JSON Schema of a target"},
    {"subscribe", "print events as they come"},
    {"batch", "make the call of each line of standard input"},
    {"help", "describe a target, a function or an event"},
    {"completion", "print the script that completes this program"},
};

constexpr UsageEntry Commands[] = {
    {"call <target>.<fn> [VALUE...] [options]", "The same as TARGET FUNCTION.", "call"},
    {"list [--all]",
     "Print every registered target id, one per line. With --all, print each function with its arguments.", "list"},
    {"schema <target>", "Pretty-print the target's JSON Schema.", "schema"},
    {"subscribe <target>.<event>... [options]",
     "Print each event as one line of JSON until Ctrl+C. '<target>.*' is each event of the target.", "subscribe"},
    {"batch [--keep-going]",
     "Read one call from each line of stdin, as TARGET FUNCTION [VALUE...]. Stop at the first error, or go on with "
     "--keep-going.",
     "batch"},
    {"help [<target>[.<name>]]", "Describe a target, a function or an event. Without one, print the usage text.",
     "help"},
    {"completion bash|zsh|fish", "Print the script that completes this program in the shell.", "completion"},
};

constexpr UsageEntry CallOptions[] = {
    {"--arg NAME=VALUE, -a NAME=VALUE", "Give an argument by its name."},
    {"--string NAME=VALUE", "The same, and VALUE is text."},
    {"--timeout SECONDS",
     "Wait that long, 0 without a limit. The default is the time of the function, else 2 seconds."},
    {"--", "The words after it are values."},
    {"--help, -h", "Describe the function. It does not run.", "help"},
};

constexpr UsageEntry SubscribeOptions[] = {
    {"--count N", "End after N events.", "subscribe"},
    {"--timeout SECONDS", "End after that time. It is an error when the N events did not come.", "subscribe"},
    {"--initial", "Print the state first, for events whose schema has a query.", "subscribe"},
    {"--reconnect", "Wait for the server, and subscribe again after an end.", "subscribe"},
};

constexpr UsageEntry OutputOptions[] = {
    {"--compact", "Print JSON on one line."},
    {"--field PATH", "Print a part of the result, such as items.0.name."},
    {"--quiet", "Print only errors."},
};

constexpr UsageEntry GeneralOptions[] = {
    {"--socket PATH, -s PATH", "Talk to the socket at PATH."},
};

constexpr UsageGroup Options[] = {
    {"Options of a call", CallOptions},
    {"Options of subscribe", SubscribeOptions},
    {"Options of the output", OutputOptions},
    {"Other options", GeneralOptions},
};

constexpr ExitCodeEntry ExitCodes[] = {
    {0, "Success, also when a function returns false."},
    {1, "An error from the server, or another failure. Also a connection that ended after the call went out."},
    {2, "Wrong usage."},
    {3, "No connection. The call did not go out."},
    {4, "No answer in time. The call can still run."},
};

constexpr qsizetype LineWidth = 80;

// Writes `head` and then `text`, which wraps at the width of a terminal and
// starts at `column` in each line. A long `head` has its own line.
void printEntry(QTextStream& out, const QString& head, const QString& text, qsizetype column)
{
    QString line = head;
    if (!head.isEmpty() && head.size() + 2 > column) {
        out << line << "\n";
        line.clear();
    }
    line = line.leftJustified(column);
    bool isEmpty = true;
    const QStringList words = text.split(QLatin1Char(' '));
    for (const QString& word : words) {
        if (!isEmpty && line.size() + 1 + word.size() > LineWidth) {
            out << line << "\n";
            line = QString(column, QLatin1Char(' '));
            isEmpty = true;
        }
        line += (isEmpty ? QString() : QStringLiteral(" ")) + word;
        isEmpty = false;
    }
    out << line << "\n";
}

QString headOf(const UsageEntry& entry)
{
    return QStringLiteral("  ") + QLatin1String(entry.syntax);
}

} // namespace

std::span<const Subcommand> subcommands()
{
    return Subcommands;
}

bool isCommand(const QString& command)
{
    return std::any_of(std::begin(Subcommands), std::end(Subcommands), [&command](const Subcommand& known) {
        return command == QLatin1String(known.name);
    });
}

const char* usageOfCall()
{
    return "TARGET FUNCTION invokes a function on a target and prints its return value. Events the target sends to "
           "the call go to stderr.";
}

std::span<const UsageEntry> usageOfSubcommands()
{
    return Commands;
}

std::span<const UsageGroup> usageOfOptions()
{
    return Options;
}

std::span<const ExitCodeEntry> usageOfExitCodes()
{
    return ExitCodes;
}

bool isEnabled(const UsageEntry& entry, const QStringList& disabledCommands)
{
    return !entry.subcommand || !disabledCommands.contains(QLatin1String(entry.subcommand));
}

void printUsage(const Program& program, QTextStream& out)
{
    out << "usage: " << program.name << " [--socket PATH] TARGET FUNCTION [VALUE...] [options]\n"
        << "       " << program.name << " [--socket PATH] <subcommand> [args]\n";
    if (!program.description.isEmpty()) {
        out << program.description << "\n";
    }
    out << "\n";
    printEntry(out, {}, QString::fromLatin1(usageOfCall()), 0);
    out << "\nSubcommands:\n";
    for (const UsageEntry& entry : Commands) {
        if (isEnabled(entry, program.disabledCommands)) {
            out << headOf(entry) << "\n";
            printEntry(out, {}, QString::fromLatin1(entry.text), 6);
        }
    }
    for (const UsageGroup& group : Options) {
        QList<UsageEntry> entries;
        qsizetype column = 0;
        for (const UsageEntry& entry : group.entries) {
            if (isEnabled(entry, program.disabledCommands)) {
                entries.append(entry);
                column = std::max(column, headOf(entry).size() + 2);
            }
        }
        if (entries.isEmpty()) {
            continue;
        }
        out << "\n" << group.title << ":\n";
        for (const UsageEntry& entry : std::as_const(entries)) {
            printEntry(out, headOf(entry), QString::fromLatin1(entry.text), column);
        }
    }
    out << "\nExit codes:\n";
    for (const ExitCodeEntry& entry : ExitCodes) {
        printEntry(out, QStringLiteral("  %1").arg(entry.code), QString::fromLatin1(entry.text), 5);
    }
    if (!program.socketHelp.isEmpty()) {
        out << "\n";
        printEntry(out, {}, program.socketHelp, 0);
    }
}

} // namespace PhosphorIpcCli
