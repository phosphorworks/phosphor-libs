// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

// What can stand at the cursor of a command line. The scripts for the shells
// (subcommand_completion.cpp) ask for it, so the rules are here and not in the
// language of each shell.
namespace PhosphorIpcCli {

struct Candidate
{
    enum class Kind {
        // A whole word: a space follows.
        Word,
        // The start of a word, such as "theme." or "mode=".
        Part,
        // No candidate: the shell completes a file name. `value` is the
        // start of the word that does not belong to the name, such as
        // "--socket=".
        Files,
    };
    Kind kind = Kind::Word;
    QString value;
    QString description = {};
};

struct CompletionRequest
{
    // The words after the name of the program and before the one at the
    // cursor, and that one up to the cursor. All without the quotes of the shell.
    QStringList words;
    QString current;
    // The socket when the words name none.
    QString socketPath;
    QStringList disabledCommands;
    // Whether the words follow a word of a host, such as "ctl". Such a host has
    // no --version, and no script of its own.
    bool isInHost = false;
};

// Every candidate starts with `current`, and has no control character. Asks the
// server where it needs to, for at most about a second. Without a server, only
// the subcommands and the options are left.
[[nodiscard]] QList<Candidate> completionCandidates(const CompletionRequest& request);

} // namespace PhosphorIpcCli
