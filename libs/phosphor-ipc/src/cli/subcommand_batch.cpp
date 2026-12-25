// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "arguments.h"

#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QLatin1String>
#include <QString>
#include <QStringList>

#include <iostream>
#include <optional>
#include <string>

namespace PhosphorIpcCli {

namespace {

// Makes the call of one line.
int runLine(Caller& caller, const QString& command, QStringList words, Output output)
{
    QString error;
    if (!stripOutputFlags(words, &output, &error)) {
        return failUsage(command, error);
    }
    if (words.value(0) == QLatin1String("call")) {
        QString target;
        QString fn;
        if (!splitDotted(words.value(1), &target, &fn)) {
            return failUsage(command, QStringLiteral("call expects <target>.<fn>"));
        }
        return caller.callWord(command, words.at(1), words.mid(2), output);
    }
    const QString target = words.value(0);
    const QString fn = words.value(1);
    if (isCommand(target) || target.isEmpty() || target.startsWith(QLatin1Char('-')) || fn.isEmpty()
        || fn.startsWith(QLatin1Char('-'))) {
        return failUsage(command, QStringLiteral("expects TARGET FUNCTION [VALUE...]"));
    }
    return caller.call(command, target, fn, words.mid(2), output);
}

} // namespace

int runBatch(const QStringList& args, const QString& socketPath, const Output& output)
{
    const QString command = QStringLiteral("batch");
    bool keepsGoing = false;
    for (const QString& word : args) {
        if (word != QLatin1String("--keep-going")) {
            return failUsage(command, QStringLiteral("takes only --keep-going, got '%1'").arg(word));
        }
        keepsGoing = true;
    }

    Caller caller(socketPath);
    int result = ExitSuccess;
    std::string raw;
    // Each call runs when its line comes, so that a program can drive this
    // one through a pipe. std::getline waits for no more than a line.
    for (int number = 1; std::getline(std::cin, raw); ++number) {
        const QString line = QString::fromStdString(raw);
        // Not for splitLine(): a backslash can keep a space at the end.
        const QString text = line.trimmed();
        if (text.isEmpty() || text.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const QString label = QStringLiteral("%1: line %2").arg(command).arg(number);
        QString error;
        const std::optional<QStringList> words = splitLine(line, &error);
        const int code = words ? runLine(caller, label, *words, output) : failUsage(label, error);
        if (result == ExitSuccess) {
            result = code;
        }
        if (code != ExitSuccess && !keepsGoing) {
            break;
        }
    }
    // The code promises that no call went out, also not one of a later line.
    return result == ExitNoConnection && caller.hasSentCall() ? ExitError : result;
}

} // namespace PhosphorIpcCli
