// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include "subcommands.h"

#include <PhosphorIpc/IpcRouter.h>

#include <QCoreApplication>
#include <QLatin1String>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <iterator>
#include <optional>
#include <span>

namespace PhosphorIpcCli {

namespace {

void printUsage(const Program& program, QTextStream& out)
{
    const auto has = [&program](const char* command) {
        return !program.disabledCommands.contains(QLatin1String(command));
    };
    out << "usage: " << program.name << " [--socket PATH] TARGET FUNCTION [VALUE...] [options]\n"
        << "       " << program.name << " [--socket PATH] <subcommand> [args]\n";
    if (!program.description.isEmpty()) {
        out << program.description << "\n";
    }
    out << "\nTARGET FUNCTION invokes a function on a target and prints its return value.\n"
        << "Events the target sends to the call go to stderr.\n"
        << "\nSubcommands:\n";
    if (has("call")) {
        out << "  call <target>.<fn> [VALUE...] [options]\n"
            << "      The same as TARGET FUNCTION.\n";
    }
    if (has("list")) {
        out << "  list [--all]\n"
            << "      Print every registered target id, one per line. With --all, print each\n"
            << "      function with its arguments.\n";
    }
    if (has("schema")) {
        out << "  schema <target>\n"
            << "      Pretty-print the target's JSON Schema.\n";
    }
    if (has("subscribe")) {
        out << "  subscribe <target>.<event>... [options]\n"
            << "      Print each event as one line of JSON until Ctrl+C. '<target>.*' is each\n"
            << "      event of the target.\n";
    }
    if (has("batch")) {
        out << "  batch [--keep-going]\n"
            << "      Read one call from each line of stdin, as TARGET FUNCTION [VALUE...].\n"
            << "      Stop at the first error, or go on with --keep-going.\n";
    }
    if (has("help")) {
        out << "  help [<target>[.<name>]]\n"
            << "      Describe a target, a function or an event. Without one, print this text.\n";
    }
    if (has("completion")) {
        out << "  completion bash|zsh|fish\n"
            << "      Print the script that completes this program in the shell.\n";
    }
    out << "\nOptions of a call:\n"
        << "  --arg NAME=VALUE, -a NAME=VALUE  Give an argument by its name.\n"
        << "  --string NAME=VALUE              The same, and VALUE is text.\n"
        << "  --timeout SECONDS                Wait that long, 0 without a limit. The default\n"
        << "                                   is the time of the function, else 2 seconds.\n"
        << "  --                               The words after it are values.\n";
    if (has("help")) {
        out << "  --help, -h                       Describe the function. It does not run.\n";
    }
    if (has("subscribe")) {
        out << "\nOptions of subscribe:\n"
            << "  --count N          End after N events.\n"
            << "  --timeout SECONDS  End after that time. It is an error when the N events did\n"
            << "                     not come.\n"
            << "  --initial          Print the state first, for events whose schema has a query.\n"
            << "  --reconnect        Wait for the server, and subscribe again after an end.\n";
    }
    out << "\nOptions of the output:\n"
        << "  --compact     Print JSON on one line.\n"
        << "  --field PATH  Print a part of the result, such as items.0.name.\n"
        << "  --quiet       Print only errors.\n"
        << "\nOptions:\n"
        << "  --socket PATH, -s PATH  Talk to the socket at PATH.\n"
        << "\nExit codes: 0 success, 1 error, 2 wrong usage, 3 no connection (the call did\n"
        << "not go out), 4 no answer in time (the call can still run).\n";
    if (!program.socketHelp.isEmpty()) {
        out << "\n" << program.socketHelp << "\n";
    }
}

constexpr Subcommand Subcommands[] = {
    {"call", "call a function of a target"},
    {"list", "list the targets"},
    {"schema", "print the JSON Schema of a target"},
    {"subscribe", "print events as they come"},
    {"batch", "make the call of each line of standard input"},
    {"help", "describe a target, a function or an event"},
    {"completion", "print the script that completes this program"},
};

bool isHelpOption(const QString& word)
{
    return word == QLatin1String("--help") || word == QLatin1String("-h");
}

// Whether the words after a subcommand or a function ask for its help. A value
// of an option does not.
bool asksForHelp(const QStringList& words)
{
    static const QStringList withValue{QStringLiteral("--arg"), QStringLiteral("-a"), QStringLiteral("--string"),
                                       QStringLiteral("--timeout"), QStringLiteral("--count")};
    for (qsizetype i = 0; i < words.size() && words.at(i) != QLatin1String("--"); ++i) {
        if (isHelpOption(words.at(i))) {
            return true;
        }
        if (withValue.contains(words.at(i))) {
            ++i;
        }
    }
    return false;
}

// Runs a subcommand, or the call `command` FUNCTION. Nothing for a word that
// is neither.
std::optional<int> dispatch(const Program& program, const QString& command, const QStringList& args,
                            const QString& socketPath, const Output& output)
{
    if (program.disabledCommands.contains(command)) {
        return std::nullopt;
    }
    const bool hasHelp = !program.disabledCommands.contains(QLatin1String("help"));
    const QString first = args.value(0);
    if (isCommand(command)
        && ((command == QLatin1String("help") && args.isEmpty()) || (hasHelp && isHelpOption(first))
            || (hasHelp && command != QLatin1String("call") && asksForHelp(args)))) {
        QTextStream out(stdout);
        printUsage(program, out);
        return isWritten(out) ? ExitSuccess : failOutput(command);
    }
    if (command == QLatin1String("call")) {
        QString target;
        QString fn;
        if (hasHelp && asksForHelp(args.mid(1)) && splitDotted(first, &target, &fn)) {
            return runWordHelp(first, socketPath, output);
        }
        return runCall(args, socketPath, output);
    }
    if (command == QLatin1String("list")) {
        return runList(args, socketPath, output);
    }
    if (command == QLatin1String("schema")) {
        return runSchema(args, socketPath, output);
    }
    if (command == QLatin1String("subscribe")) {
        return runSubscribe(args, socketPath, output);
    }
    if (command == QLatin1String("batch")) {
        return runBatch(args, socketPath, output);
    }
    if (command == QLatin1String("help")) {
        return runHelp(args, socketPath, output);
    }
    if (command == QLatin1String("completion")) {
        return runCompletion(args, socketPath, output, program.disabledCommands);
    }
    if (command.isEmpty() || command.startsWith(QLatin1Char('-'))) {
        return std::nullopt;
    }
    if (hasHelp && isHelpOption(first)) {
        return runHelp({command}, socketPath, output);
    }
    if (first.isEmpty() || first.startsWith(QLatin1Char('-'))) {
        return std::nullopt;
    }
    if (hasHelp && asksForHelp(args.mid(1))) {
        return runFunctionHelp(command, first, socketPath, output);
    }
    return Caller(socketPath).call(QStringLiteral("call"), command, first, args.mid(1), output);
}

QString unknownCommand(const QString& command)
{
    return QStringLiteral("unknown subcommand '%1', and no TARGET FUNCTION").arg(command);
}

} // namespace

Program programForApp(const QString& programName, const QString& appName, const QString& version,
                      const QString& description)
{
    Program program;
    program.name = programName;
    program.version = version;
    program.description = description;
    program.defaultSocket = [appName] {
        return PhosphorIpc::IpcRouter::socketPathForApp(appName);
    };
    program.socketHelp = QStringLiteral("Without --socket, the socket is $%1, else $XDG_RUNTIME_DIR/%2.sock.")
                             .arg(PhosphorIpc::IpcRouter::socketEnvironmentVariable(appName), appName);
    return program;
}

int run(const Program& program, int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(program.name);
    QCoreApplication::setApplicationVersion(program.version);

    QTextStream out(stdout);
    QTextStream err(stderr);

    // We dispatch subcommands manually (QCommandLineParser treats
    // positional args weakly). stripSocketFlag pulls --socket / -s out of
    // the arg list wherever it appears, before OR after the subcommand, so
    // users don't have to remember the order.
    QStringList args = QCoreApplication::arguments();
    args.removeFirst();
    QString socketErr;
    QString socketPathCli = stripSocketFlag(args, &socketErr);
    if (!socketErr.isEmpty()) {
        return failUsage({}, socketErr);
    }
    Output output;
    if (!stripOutputFlags(args, &output, &socketErr)) {
        return failUsage({}, socketErr);
    }

    if (args.isEmpty() || args.front() == QLatin1String("--help") || args.front() == QLatin1String("-h")) {
        printUsage(program, args.isEmpty() ? err : out);
        return args.isEmpty() ? ExitUsage : ExitSuccess;
    }
    if (args.front() == QLatin1String("--version") || args.front() == QLatin1String("-v")) {
        out << program.name << " " << program.version << "\n";
        return ExitSuccess;
    }

    const QString subcommand = args.takeFirst();
    // The flag may also follow the subcommand:
    // `<program> call foo.bar --socket /x`.
    socketErr.clear();
    const QString postSubcommandSocket = stripSocketFlag(args, &socketErr);
    if (!socketErr.isEmpty()) {
        return failUsage({}, socketErr);
    }
    if (!postSubcommandSocket.isEmpty()) {
        socketPathCli = postSubcommandSocket;
    }
    const QString socketPath =
        !socketPathCli.isEmpty() ? socketPathCli : (program.defaultSocket ? program.defaultSocket() : QString());

    if (const std::optional<int> code = dispatch(program, subcommand, args, socketPath, output)) {
        return *code;
    }
    const int code = failUsage({}, unknownCommand(subcommand));
    printUsage(program, err);
    return code;
}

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

int runCommand(const QString& programName, const QString& command, const QStringList& args, const QString& socketPath,
               const QStringList& disabledCommands)
{
    setProgramName(programName);
    QStringList words = args;
    QString error;
    const QString givenPath = stripSocketFlag(words, &error);
    if (!error.isEmpty()) {
        return failUsage(command, error);
    }
    Output output;
    if (!stripOutputFlags(words, &output, &error)) {
        return failUsage(command, error);
    }
    Program program;
    program.name = programName;
    program.disabledCommands = disabledCommands;
    if (const std::optional<int> code =
            dispatch(program, command, words, givenPath.isEmpty() ? socketPath : givenPath, output)) {
        return *code;
    }
    return failUsage({}, unknownCommand(command));
}

} // namespace PhosphorIpcCli
