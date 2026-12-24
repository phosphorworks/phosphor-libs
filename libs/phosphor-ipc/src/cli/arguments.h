// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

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
