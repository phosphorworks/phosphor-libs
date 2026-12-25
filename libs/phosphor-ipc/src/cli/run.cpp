// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include "subcommands.h"
#include "usage.h"

#include <PhosphorIpc/IpcRouter.h>

#include <QCoreApplication>
#include <QLatin1String>
#include <QStringList>
#include <QTextStream>

#include <optional>

namespace PhosphorIpcCli {

namespace {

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
