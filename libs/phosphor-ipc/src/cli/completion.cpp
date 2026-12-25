// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "completion.h"

#include "arguments.h"
#include "inspector.h"
#include "schematext.h"
#include "text.h"
#include "usage.h"

#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QDeadlineTimer>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <optional>
#include <utility>

namespace PhosphorIpcCli {

namespace {

// A shell waits for the answer, with the user in front of it.
constexpr int TotalTimeoutMs = 1000;

struct Option
{
    const char* name;
    bool takesValue;
    const char* description;
};

constexpr Option GlobalOptions[] = {
    {"--socket", true, "talk to the socket at this path"},
    {"-s", true, "talk to the socket at this path"},
    {"--quiet", false, "print only errors"},
};
constexpr Option CompactOption[] = {{"--compact", false, "print JSON on one line"}};
constexpr Option FieldOption[] = {{"--field", true, "print a part of the result"}};
constexpr Option FirstOptions[] = {
    {"--help", false, "show the usage"},
    {"--version", false, "show the version"},
};
constexpr Option CallOptions[] = {
    {"--arg", true, "give an argument by its name"},
    {"-a", true, "give an argument by its name"},
    {"--string", true, "give an argument by its name, as text"},
    {"--timeout", true, "seconds to wait, 0 without a limit"},
};
constexpr Option SubscribeOptions[] = {
    {"--count", true, "end after this number of events"},
    {"--timeout", true, "end after these seconds"},
    {"--initial", false, "print the state first"},
    {"--reconnect", false, "subscribe again after an end"},
};
constexpr Option ListOptions[] = {{"--all", false, "print each function with its arguments"}};
constexpr Option BatchOptions[] = {{"--keep-going", false, "go on after an error"}};
constexpr Option HelpOption[] = {{"--help", false, "show the help"}};

bool isNamedValue(const QString& option)
{
    return option == QLatin1String("--arg") || option == QLatin1String("-a") || option == QLatin1String("--string");
}

bool isSocketOption(const QString& option)
{
    return option == QLatin1String("--socket") || option == QLatin1String("-s");
}

// The path after a "~" or a variable at its start, which the shell has not
// replaced yet.
QString expandedPath(const QString& path)
{
    if (path.startsWith(QLatin1String("~/"))) {
        return QDir::homePath() + path.sliced(1);
    }
    static const QRegularExpression variable(
        QStringLiteral("^\\$(?:([A-Za-z_][A-Za-z0-9_]*)|\\{([A-Za-z_][A-Za-z0-9_]*)\\})"));
    const QRegularExpressionMatch match = variable.match(path);
    if (!match.hasMatch()) {
        return path;
    }
    const QString name = match.captured(1) + match.captured(2);
    return qEnvironmentVariable(qPrintable(name)) + path.sliced(match.capturedLength());
}

class Completer
{
public:
    explicit Completer(const CompletionRequest& request)
        : m_request(request)
        , m_socketPath(request.socketPath)
    {
        readWords();
    }

    QList<Candidate> candidates()
    {
        if (!m_pendingOption.isEmpty()) {
            completeOptionValue(m_pendingOption, {}, m_request.current);
        } else if (!m_hasOptions || !isOptionWord(m_request.current)) {
            completePositional();
        } else if (m_request.current == QLatin1String("-")) {
            // A negative number can start like this too.
            completePositional();
            completeOption();
        } else if (const qsizetype equals = equalsOf(m_request.current); equals > 0) {
            completeOptionValue(m_request.current.left(equals), m_request.current.left(equals + 1),
                                m_request.current.mid(equals + 1));
        } else {
            completeOption();
        }
        return std::move(m_candidates);
    }

private:
    [[nodiscard]] static bool isOptionWord(const QString& word)
    {
        bool isNumber = false;
        static_cast<void>(word.toDouble(&isNumber));
        return word.startsWith(QLatin1Char('-')) && !isNumber;
    }

    // Where --option=VALUE has its first "=", or -1.
    [[nodiscard]] static qsizetype equalsOf(const QString& word)
    {
        return word.startsWith(QLatin1String("--")) ? word.indexOf(QLatin1Char('=')) : -1;
    }

    [[nodiscard]] bool isEnabled(const QString& command) const
    {
        return !m_request.disabledCommands.contains(command)
            && !(m_request.isInHost && command == QLatin1String("completion"));
    }

    // "call theme.setMode" and the short form "theme setMode".
    [[nodiscard]] bool isShortCall() const
    {
        return !m_command.isEmpty() && !isCommand(m_command) && isEnabled(m_command);
    }
    [[nodiscard]] bool isCall() const
    {
        return isShortCall() || m_command == QLatin1String("call");
    }

    // The options that count after the words so far.
    [[nodiscard]] QList<Option> options() const
    {
        QList<Option> found;
        const auto add = [&found](const auto& list) {
            found.append(QList<Option>(std::begin(list), std::end(list)));
        };
        if (m_command.isEmpty()) {
            if (!m_request.isInHost) {
                add(FirstOptions);
            }
        } else if (isEnabled(m_command)) {
            if (isCall()) {
                add(CallOptions);
            } else if (m_command == QLatin1String("subscribe")) {
                add(SubscribeOptions);
            } else if (m_command == QLatin1String("list")) {
                add(ListOptions);
            } else if (m_command == QLatin1String("batch")) {
                add(BatchOptions);
            }
            if (isEnabled(QStringLiteral("help"))) {
                add(HelpOption);
            }
        }
        add(GlobalOptions);
        // Only for a command that prints JSON.
        const bool printsResult = m_command.isEmpty() || isCall() || m_command == QLatin1String("schema")
            || m_command == QLatin1String("batch");
        if (printsResult) {
            add(CompactOption);
        }
        if (printsResult || m_command == QLatin1String("subscribe")) {
            add(FieldOption);
        }
        return found;
    }

    [[nodiscard]] bool takesValue(const QString& option) const
    {
        const QList<Option> all = options();
        return std::any_of(all.cbegin(), all.cend(), [&option](const Option& known) {
            return known.takesValue && option == QLatin1String(known.name);
        });
    }

    void readWords()
    {
        const QStringList& words = m_request.words;
        for (qsizetype i = 0; i < words.size(); ++i) {
            const QString& word = words.at(i);
            if (!m_hasOptions || !isOptionWord(word) || word.size() == 1) {
                if (m_command.isEmpty()) {
                    m_command = word;
                } else {
                    m_positional.append(word);
                }
                continue;
            }
            if (word == QLatin1String("--")) {
                m_hasOptions = false;
                continue;
            }
            const qsizetype equals = equalsOf(word);
            const QString option = equals < 0 ? word : word.left(equals);
            m_givenOptions.insert(option);
            QString value = equals < 0 ? QString() : word.mid(equals + 1);
            if (equals < 0 && takesValue(option)) {
                if (i + 1 == words.size()) {
                    m_pendingOption = option;
                    return;
                }
                value = words.at(++i);
            }
            if (isSocketOption(option)) {
                m_socketPath = expandedPath(value);
            } else if (isNamedValue(option)) {
                m_givenNames.insert(value.section(QLatin1Char('='), 0, 0));
            }
        }
    }

    void add(Candidate::Kind kind, const QString& value, const QString& description = {})
    {
        // A control character can end the line of the answer, and the shell
        // would run what a newline ends.
        if (value.isEmpty() || !value.startsWith(m_request.current) || sanitiseForSingleLine(value) != value) {
            return;
        }
        const bool isKnown =
            std::any_of(m_candidates.cbegin(), m_candidates.cend(), [&value](const Candidate& candidate) {
                return candidate.value == value;
            });
        if (!isKnown) {
            m_candidates.append({kind, value, sanitiseForSingleLine(description)});
        }
    }

    void completeOption()
    {
        const QList<Option> all = options();
        for (const Option& option : all) {
            const QString name = QLatin1String(option.name);
            // --arg can come again.
            if (isNamedValue(name) || !m_givenOptions.contains(name)) {
                add(Candidate::Kind::Word, name, QLatin1String(option.description));
            }
        }
    }

    // `prefix` is the part of the word at the cursor before the value.
    void completeOptionValue(const QString& option, const QString& prefix, const QString& value)
    {
        if (isSocketOption(option)) {
            m_candidates.append({Candidate::Kind::Files, prefix});
            return;
        }
        if (!isNamedValue(option) || !isCall()) {
            return;
        }
        const qsizetype equals = value.indexOf(QLatin1Char('='));
        const QString name = value.left(equals);
        for (const QJsonArray& params : forms()) {
            for (qsizetype i = 0; i < params.size(); ++i) {
                const QJsonObject param = params.at(i).toObject();
                const QString paramName = param.value(QLatin1String("name")).toString();
                if (equals >= 0 && paramName == name) {
                    addValues(param, prefix + name + QLatin1Char('='));
                } else if (equals < 0 && !paramName.isEmpty() && i >= m_values.size()
                           && !m_givenNames.contains(paramName)) {
                    add(Candidate::Kind::Part, prefix + paramName + QLatin1Char('='), describe(param));
                }
            }
        }
    }

    void completePositional()
    {
        if (m_command.isEmpty()) {
            completeCommand();
        } else if (m_command == QLatin1String("completion") && isEnabled(m_command)) {
            if (m_positional.isEmpty()) {
                for (const char* const shell : {"bash", "zsh", "fish"}) {
                    add(Candidate::Kind::Word, QLatin1String(shell));
                }
            }
        } else if (!isEnabled(m_command)) {
            return;
        } else if (m_command == QLatin1String("subscribe")) {
            completeDotted(Entries::Events);
        } else if ((m_command == QLatin1String("schema") || m_command == QLatin1String("help"))
                   && m_positional.isEmpty()) {
            for (const QString& target : targets()) {
                add(Candidate::Kind::Word, target);
            }
            if (m_command == QLatin1String("help")) {
                completeDotted(Entries::All);
            }
        } else if (m_command == QLatin1String("call") && m_positional.isEmpty()) {
            completeDotted(Entries::Functions);
        } else if (isShortCall() && m_positional.isEmpty()) {
            addEntries(m_command, {}, QLatin1StringView("functions"));
        } else if (isCall()) {
            for (const QJsonArray& params : forms()) {
                const QJsonObject param = params.at(m_values.size()).toObject();
                if (!m_givenNames.contains(param.value(QLatin1String("name")).toString())) {
                    addValues(param, {});
                }
            }
        }
    }

    void completeCommand()
    {
        for (const Subcommand& command : subcommands()) {
            const QString name = QLatin1String(command.name);
            if (isEnabled(name)) {
                add(Candidate::Kind::Word, name, QLatin1String(command.description));
            }
        }
        for (const QString& target : targets()) {
            // A subcommand wins over a target with its name.
            if (!isCommand(target) && isEnabled(target)) {
                add(Candidate::Kind::Word, target, QStringLiteral("target"));
            }
        }
    }

    enum class Entries {
        Functions,
        Events,
        All,
    };

    // "target." first, and after it the names in that target. The names of
    // targets and functions can have dots.
    void completeDotted(Entries entries)
    {
        const QString& current = m_request.current;
        for (const QString& target : targets()) {
            const QString prefix = target + QLatin1Char('.');
            if (!current.startsWith(prefix)) {
                add(Candidate::Kind::Part, prefix, QStringLiteral("target"));
                continue;
            }
            if (entries != Entries::Events) {
                addEntries(target, prefix, QLatin1StringView("functions"));
            }
            if (entries != Entries::Functions) {
                addEntries(target, prefix, QLatin1StringView("signals"));
            }
            if (entries == Entries::Events) {
                add(Candidate::Kind::Word, prefix + QLatin1Char('*'), QStringLiteral("each event of the target"));
            }
        }
    }

    void addEntries(const QString& target, const QString& prefix, QLatin1StringView list)
    {
        const QJsonArray entries = schema(target).value(list).toArray();
        for (const QJsonValue& value : entries) {
            const QJsonObject entry = value.toObject();
            const QString name = entry.value(QLatin1String("name")).toString();
            // A word that starts with "-" would be an option.
            if (name.isEmpty() || (prefix.isEmpty() && name.startsWith(QLatin1Char('-')))
                || m_positional.contains(prefix + name)) {
                continue;
            }
            const QString description = entry.value(QLatin1String("description")).toString();
            add(Candidate::Kind::Word, prefix + name, description.isEmpty() ? signature(entry) : description);
        }
    }

    void addValues(const QJsonObject& param, const QString& prefix)
    {
        const QString type = param.value(QLatin1String("type")).toString();
        QStringList values;
        const QJsonArray allowed = param.value(QLatin1String("enum")).toArray();
        for (const QJsonValue& value : allowed) {
            values.append(valueWord(value));
        }
        if (values.isEmpty() && type == QLatin1String("boolean")) {
            values = {QStringLiteral("true"), QStringLiteral("false")};
        }
        for (const QString& value : std::as_const(values)) {
            // Such a word would be an option.
            if (!prefix.isEmpty() || !m_hasOptions || !isOptionWord(value)) {
                add(Candidate::Kind::Word, prefix + value, describe(param));
            }
        }
    }

    [[nodiscard]] static QString describe(const QJsonObject& param)
    {
        const QString description = param.value(QLatin1String("description")).toString();
        return description.isEmpty() ? param.value(QLatin1String("type")).toString() : description;
    }

    // The parameters of each form of the function that the words name, and
    // the values after its name in m_values.
    QList<QJsonArray> forms()
    {
        const QString word = m_positional.value(0);
        m_values = m_positional.mid(1);
        if (isShortCall()) {
            return formsOf(m_command, word);
        }
        // The names can have dots. The longest target with the function wins,
        // and it comes last in the sorted list.
        const QStringList known = targets();
        for (auto target = known.crbegin(); target != known.crend(); ++target) {
            if (word.startsWith(*target + QLatin1Char('.'))) {
                const QList<QJsonArray> found = formsOf(*target, word.mid(target->size() + 1));
                if (!found.isEmpty()) {
                    return found;
                }
            }
        }
        return {};
    }

    QList<QJsonArray> formsOf(const QString& target, const QString& fn)
    {
        QList<QJsonArray> found;
        const QJsonArray entries = entriesNamed(schema(target), QLatin1StringView("functions"), fn);
        for (const QJsonValue& entry : entries) {
            found.append(entry.toObject().value(QLatin1String("params")).toArray());
        }
        return found;
    }

    Inspector& inspector()
    {
        if (!m_inspector) {
            m_inspector.emplace(m_socketPath, QDeadlineTimer(TotalTimeoutMs));
        }
        return *m_inspector;
    }
    QStringList targets()
    {
        QStringList names = inspector().targets().value_or(QStringList());
        // Such a word would be an option, which the name must not choose.
        names.removeIf([](const QString& name) {
            return name.startsWith(QLatin1Char('-'));
        });
        return names;
    }
    QJsonObject schema(const QString& target)
    {
        return inspector().schema(target).value_or(QJsonObject());
    }

    const CompletionRequest& m_request;
    QString m_socketPath;
    std::optional<Inspector> m_inspector;
    // What the words before the cursor say.
    QString m_command;
    QStringList m_positional;
    QSet<QString> m_givenOptions;
    // The names after --arg and --string.
    QSet<QString> m_givenNames;
    // The option before the cursor, when the word at the cursor is its value.
    QString m_pendingOption;
    bool m_hasOptions = true;
    // The values of the call without a name.
    QStringList m_values;
    QList<Candidate> m_candidates;
};

} // namespace

QList<Candidate> completionCandidates(const CompletionRequest& request)
{
    return Completer(request).candidates();
}

} // namespace PhosphorIpcCli
