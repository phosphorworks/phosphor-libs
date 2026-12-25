// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorIpcCli/phosphoripccli_export.h>

#include <QString>
#include <QStringList>

#include <functional>

// The command-line client of a phosphor-ipc socket, as a library. Each app
// has its own small program (for example examplectl) that names the app and
// its socket, and calls run(). The subcommands are the same in each:
//
//   TARGET FUNCTION [VALUE...] [--arg NAME=VALUE] [--string NAME=VALUE]
//       [--timeout SECONDS]
//   call <target>.<fn>, with the same words after it
//   list [--all]
//   schema <target>
//   subscribe <target>.<event>... [--count N] [--timeout SECONDS] [--initial]
//       [--reconnect]
//   batch [--keep-going]
//   help [<target>[.<name>]]
//   completion bash|zsh|fish
//
// The first form calls a function too. A subcommand wins over a target with
// the same name, so no target has the name of one. The schema of the target
// gives the names and the types of the arguments, and the text of the help.
// --help after a target or a function is the help of it, and calls nothing.
//
// --compact, --field PATH and --quiet say what each of them prints. batch reads
// one call from each line of stdin.
//
// --socket PATH (or -s PATH), before or after the subcommand, overrides the
// app's socket.
namespace PhosphorIpcCli {

struct Program
{
    // The name of the program, for the usage text and the messages.
    QString name;
    QString version;
    // What the program controls, in one line under the usage line.
    QString description;
    // The socket path when there is no --socket. Empty when none is found:
    // the program then fails with exit code 3.
    std::function<QString()> defaultSocket;
    // How defaultSocket finds the path, for --help.
    QString socketHelp;
    // Subcommands that the program does not have. A target cannot use such a
    // name either. --help after another word goes away with "help".
    QStringList disabledCommands;
};

// A Program for the app `appName`: its socket is
// IpcRouter::socketPathForApp(appName), $<APP>_SOCKET or
// $XDG_RUNTIME_DIR/<app>.sock.
[[nodiscard]] PHOSPHORIPCCLI_EXPORT Program programForApp(const QString& programName, const QString& appName,
                                                          const QString& version, const QString& description);

// Runs the program on the command line: makes the QCoreApplication, runs the
// subcommand and returns the exit code:
//   0: success, also when a function returns false.
//   1: an error from the server, or another failure. Also a connection that
//      ended after the call went out, because the call can have run, and a
//      subscribe with --count that a signal ended before its last event.
//   2: a usage error.
//   3: no socket or no connection. No call went out.
//   4: no answer in time, to the call or to the request for the schema
//      before it. So the call can still run. Also a subscribe whose events
//      did not come in its time.
[[nodiscard]] PHOSPHORIPCCLI_EXPORT int run(const Program& program, int argc, char** argv);

// Whether `command` is one of the generic subcommands: call, list, schema,
// subscribe, batch, help or completion.
[[nodiscard]] PHOSPHORIPCCLI_EXPORT bool isCommand(const QString& command);

// Runs one generic subcommand, or the call `command` FUNCTION, in a program that parses its own command line
// and has its QCoreApplication already, such as `example ctl`. `args` are
// the words after the command. A --socket among them overrides `socketPath`.
// The messages start with `programName`, for example "example ctl". The
// exit codes are those of run(). 2 for a command in `disabledCommands`, which
// the program does itself or does not have. "completion" has no script for a
// `programName` of two words, but answers the script of the host (README.md).
[[nodiscard]] PHOSPHORIPCCLI_EXPORT int runCommand(const QString& programName, const QString& command,
                                                   const QStringList& args, const QString& socketPath,
                                                   const QStringList& disabledCommands = {});

} // namespace PhosphorIpcCli
