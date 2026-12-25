// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QChar>
#include <QJsonArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace PhosphorIpcCli {

// The words of a call after its function.
struct CallWords
{
    struct Named
    {
        QString name;
        QString value;
        // --string: text, whatever the schema says.
        bool isText = false;
    };
    QStringList positional;
    QList<Named> named;
    // --timeout. 0 waits without a limit.
    std::optional<int> timeoutMs;
};

// Reads VALUE..., --arg NAME=VALUE, --string NAME=VALUE and --timeout
// SECONDS. `--` ends the options, and a word that is a number is no option.
// Nothing for words that are wrong, and `*error` tells why.
[[nodiscard]] std::optional<CallWords> parseCallWords(const QStringList& words, QString* error);

// Seconds from 0 to a day, fractions allowed, as milliseconds. 0 is no limit.
// Nothing for another word, and `*error` tells why.
[[nodiscard]] std::optional<int> parseTimeout(const QString& word, QString* error);

// The words of a line, without their quotes.
struct LineWords
{
    QStringList words;
    // Whether the last word goes up to the end of the line. Else a space
    // follows it, or there is none.
    bool endsInWord = false;
    // The quote that has no end, or null.
    QChar openQuote;
};
// Reads the line as splitLine() does, also when a quote has no end.
[[nodiscard]] LineWords readLineWords(const QString& line);

// Splits a line of a batch into words, as a shell does: '...' keeps each
// character, "..." keeps all but a \ before a " or a \, and a \ outside of them
// keeps the next character. There are no variables and no patterns. Nothing
// for a quote that does not end, and `*error` tells why.
[[nodiscard]] std::optional<QStringList> splitLine(const QString& line, QString* error);

// A call that the schema of the target allows.
struct PlannedCall
{
    QJsonArray args;
    // How long the function table lets a client wait. 0: not given.
    int timeoutMs = 0;
};

// The arguments in the order of the function, each with the type of the
// schema. `forms` are the entries of the function in the schema, one for
// each overload, in its order. The last arguments stay away when they are
// optional and missing, and the server uses its own defaults. Another missing
// argument gets the default of the schema. Nothing when no form takes the
// words, and `*error` tells why.
[[nodiscard]] std::optional<PlannedCall> planCall(const CallWords& words, const QJsonArray& forms, QString* error);

} // namespace PhosphorIpcCli
