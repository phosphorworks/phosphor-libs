// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "arguments.h"

#include <QByteArray>
#include <QChar>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QLatin1StringView>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace PhosphorIpcCli {

namespace {

// The longest --timeout: a day, well inside an int of milliseconds.
constexpr int MaxTimeoutSeconds = 24 * 60 * 60;

bool isNumber(const QString& word)
{
    bool ok = false;
    const double number = word.toDouble(&ok);
    return ok && std::isfinite(number);
}

// The word as one JSON value, or nothing.
std::optional<QJsonValue> jsonValue(const QString& word)
{
    // A document is an array or an object, so the word goes into an array.
    const QJsonDocument document = QJsonDocument::fromJson('[' + word.toUtf8() + ']');
    const QJsonArray values = document.array();
    return values.size() == 1 ? std::optional<QJsonValue>(values.first()) : std::nullopt;
}

// The word as the type of the parameter, or nothing with `*expected`.
std::optional<QJsonValue> typedValue(const QString& word, const QString& type, QString* expected)
{
    if (type == QLatin1String("string")) {
        return word;
    }
    std::optional<QJsonValue> value = jsonValue(word);
    if (!value && isNumber(word) && (type == QLatin1String("integer") || type == QLatin1String("number"))) {
        // A number that JSON does not write in this form, such as .5 or +5.
        // An integer first, because a double is not exact above 2^53.
        bool isInteger = false;
        const qint64 integer = word.toLongLong(&isInteger);
        value = isInteger ? QJsonValue(integer) : QJsonValue(word.toDouble());
    }
    // A double changes digits that do not fit in a qint64. The word tells, not
    // the value: the parser of Qt gives the integer -2^63 for a number that is
    // a little lower.
    const QString digits =
        word.startsWith(QLatin1Char('-')) || word.startsWith(QLatin1Char('+')) ? word.sliced(1) : word;
    const bool isDigits = !digits.isEmpty() && std::all_of(digits.cbegin(), digits.cend(), [](QChar c) {
        return c >= QLatin1Char('0') && c <= QLatin1Char('9');
    });
    bool fits = false;
    static_cast<void>(word.toLongLong(&fits));
    const bool isTooLarge = isDigits && !fits;
    if (type == QLatin1String("integer")) {
        if (!value || !value->isDouble() || value->toDouble() != std::floor(value->toDouble())) {
            *expected = QStringLiteral("a whole number");
            return std::nullopt;
        }
        if (isTooLarge) {
            *expected = QStringLiteral("a whole number from -2^63 to 2^63 - 1");
            return std::nullopt;
        }
        // Such as 1e3 or 5.0. Each double below 2^53 is exact.
        if (!isDigits && std::fabs(value->toDouble()) >= 9007199254740992.0) {
            *expected = QStringLiteral("a whole number, with only digits from 2^53 on");
            return std::nullopt;
        }
        return value;
    }
    if (type == QLatin1String("number")) {
        *expected = QStringLiteral("a number");
        return value && value->isDouble() ? value : std::nullopt;
    }
    if (type == QLatin1String("boolean")) {
        *expected = QStringLiteral("true or false");
        return value && value->isBool() ? value : std::nullopt;
    }
    if (type == QLatin1String("array")) {
        *expected = QStringLiteral("a JSON array");
        return value && value->isArray() ? value : std::nullopt;
    }
    if (type == QLatin1String("object")) {
        *expected = QStringLiteral("a JSON object");
        return value && value->isObject() ? value : std::nullopt;
    }
    // The schema does not know the type: JSON where it is JSON, else text.
    if (value && isTooLarge) {
        *expected = QStringLiteral("a whole number from -2^63 to 2^63 - 1, or text with --string");
        return std::nullopt;
    }
    return value ? value : std::optional<QJsonValue>(word);
}

QString nameOf(const QJsonObject& param)
{
    return param.value(QLatin1String("name")).toString();
}

// "band, count" for the messages.
QString describeParams(const QJsonArray& params)
{
    QStringList names;
    for (const QJsonValue& param : params) {
        const QString name = nameOf(param.toObject());
        names.append(name.isEmpty() ? QStringLiteral("?") : name);
    }
    return names.join(QLatin1String(", "));
}

std::optional<QJsonArray> argumentsFor(const CallWords& words, const QJsonArray& params, QString* error)
{
    if (words.positional.size() > params.size()) {
        *error = params.isEmpty()
            ? QStringLiteral("takes no arguments")
            : QStringLiteral("too many values, expects at most %1 (%2)").arg(params.size()).arg(describeParams(params));
        return std::nullopt;
    }
    const auto label = [&params](qsizetype index) {
        const QString name = nameOf(params.at(index).toObject());
        return name.isEmpty() ? QString::number(index + 1) : name;
    };
    std::vector<std::optional<QJsonValue>> values(std::size_t(params.size()));
    const auto set = [&](qsizetype index, const QString& word, bool isText) {
        std::optional<QJsonValue>& value = values[std::size_t(index)];
        if (value) {
            *error = QStringLiteral("argument '%1' is given twice").arg(label(index));
            return false;
        }
        QString expected;
        value = isText
            ? QJsonValue(word)
            : typedValue(word, params.at(index).toObject().value(QLatin1String("type")).toString(), &expected);
        if (!value) {
            *error = QStringLiteral("argument '%1' must be %2, got '%3'").arg(label(index), expected, word);
        }
        return value.has_value();
    };
    for (qsizetype i = 0; i < words.positional.size(); ++i) {
        if (!set(i, words.positional.at(i), false)) {
            return std::nullopt;
        }
    }
    for (const CallWords::Named& named : words.named) {
        const auto found = std::find_if(params.cbegin(), params.cend(), [&named](const QJsonValue& param) {
            return nameOf(param.toObject()) == named.name;
        });
        if (found == params.cend()) {
            *error = params.isEmpty()
                ? QStringLiteral("takes no arguments, got '%1'").arg(named.name)
                : QStringLiteral("no argument '%1', expects %2").arg(named.name, describeParams(params));
            return std::nullopt;
        }
        if (!set(found - params.cbegin(), named.value, named.isText)) {
            return std::nullopt;
        }
    }
    // The order counts on the wire, so only the last ones can stay away. The
    // server then uses its own defaults.
    qsizetype count = params.size();
    while (count > 0 && !values[std::size_t(count - 1)]
           && params.at(count - 1).toObject().value(QLatin1String("optional")).toBool()) {
        --count;
    }
    QJsonArray args;
    for (qsizetype i = 0; i < count; ++i) {
        const QJsonObject param = params.at(i).toObject();
        const std::optional<QJsonValue>& value = values[std::size_t(i)];
        if (!value && !param.contains(QLatin1String("default"))) {
            *error = QStringLiteral("argument '%1' is missing").arg(label(i));
            return std::nullopt;
        }
        args.append(value ? *value : param.value(QLatin1String("default")));
    }
    return args;
}

} // namespace

std::optional<int> parseTimeout(const QString& word, QString* error)
{
    bool ok = false;
    const double seconds = word.toDouble(&ok);
    if (!ok || !std::isfinite(seconds) || seconds < 0 || seconds > MaxTimeoutSeconds) {
        *error = QStringLiteral("--timeout expects seconds from 0 to %1 (0 waits without a limit), got '%2'")
                     .arg(MaxTimeoutSeconds)
                     .arg(word);
        return std::nullopt;
    }
    if (seconds == 0) {
        return 0;
    }
    // A positive value never rounds down to "no limit".
    return std::max(1, static_cast<int>(std::lround(seconds * 1000)));
}

LineWords readLineWords(const QString& line)
{
    QStringList words;
    QString word;
    // Also for '' and "", which are an empty word.
    bool inWord = false;
    QChar quote;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        const bool hasNext = i + 1 < line.size();
        const QChar next = hasNext ? line.at(i + 1) : QChar();
        if (quote.isNull() && c.isSpace()) {
            if (inWord) {
                words.append(std::exchange(word, {}));
                inWord = false;
            }
            continue;
        }
        inWord = true;
        const bool escapes =
            quote.isNull() || (quote == QLatin1Char('"') && (next == QLatin1Char('"') || next == QLatin1Char('\\')));
        if (!quote.isNull() && c == quote) {
            quote = QChar();
        } else if (quote.isNull() && (c == QLatin1Char('\'') || c == QLatin1Char('"'))) {
            quote = c;
        } else if (c == QLatin1Char('\\') && hasNext && escapes) {
            word.append(next);
            ++i;
        } else {
            word.append(c);
        }
    }
    if (inWord) {
        words.append(word);
    }
    return {words, inWord, quote};
}

std::optional<QStringList> splitLine(const QString& line, QString* error)
{
    const LineWords read = readLineWords(line);
    if (!read.openQuote.isNull()) {
        *error = QStringLiteral("a %1 has no end").arg(read.openQuote);
        return std::nullopt;
    }
    return read.words;
}

std::optional<CallWords> parseCallWords(const QStringList& words, QString* error)
{
    CallWords call;
    bool hasOptions = true;
    for (qsizetype i = 0; i < words.size(); ++i) {
        const QString& word = words.at(i);
        // A lone "-" is a value.
        if (!hasOptions || !word.startsWith(QLatin1Char('-')) || word.size() == 1 || isNumber(word)) {
            call.positional.append(word);
            continue;
        }
        if (word == QLatin1String("--")) {
            hasOptions = false;
            continue;
        }
        // --option VALUE or --option=VALUE.
        const qsizetype equals = word.startsWith(QLatin1String("--")) ? word.indexOf(QLatin1Char('=')) : -1;
        const QString option = equals < 0 ? word : word.left(equals);
        const bool isText = option == QLatin1String("--string");
        const bool isTimeout = option == QLatin1String("--timeout");
        if (!isText && !isTimeout && option != QLatin1String("--arg") && option != QLatin1String("-a")) {
            *error = QStringLiteral("unknown option '%1' (a value that starts with '-' goes after '--')").arg(word);
            return std::nullopt;
        }
        if (equals < 0 && i + 1 >= words.size()) {
            *error = QStringLiteral("%1 requires %2")
                         .arg(option, isTimeout ? QStringLiteral("a number of seconds") : QStringLiteral("NAME=VALUE"));
            return std::nullopt;
        }
        const QString value = equals < 0 ? words.at(++i) : word.mid(equals + 1);
        if (isTimeout) {
            call.timeoutMs = parseTimeout(value, error);
            if (!call.timeoutMs) {
                return std::nullopt;
            }
            continue;
        }
        const qsizetype split = value.indexOf(QLatin1Char('='));
        if (split <= 0) {
            *error = QStringLiteral("%1 expects NAME=VALUE, got '%2'").arg(option, value);
            return std::nullopt;
        }
        call.named.append({value.left(split), value.mid(split + 1), isText});
    }
    return call;
}

std::optional<PlannedCall> planCall(const CallWords& words, const QJsonArray& forms, QString* error)
{
    QStringList problems;
    // The fewest and the most arguments of the forms before. The router
    // takes the first one with the number of arguments, whatever their types.
    QList<std::pair<qsizetype, qsizetype>> counts;
    for (const QJsonValue& value : forms) {
        const QJsonObject form = value.toObject();
        const QJsonArray params = form.value(QLatin1String("params")).toArray();
        QString problem;
        std::optional<QJsonArray> args = argumentsFor(words, params, &problem);
        if (args && std::any_of(counts.cbegin(), counts.cend(), [&args](const std::pair<qsizetype, qsizetype>& count) {
                return args->size() >= count.first && args->size() <= count.second;
            })) {
            problem = QStringLiteral("the server calls another form with this number of arguments");
            args.reset();
        }
        const qsizetype optionalCount = std::count_if(params.cbegin(), params.cend(), [](const QJsonValue& param) {
            return param.toObject().value(QLatin1String("optional")).toBool();
        });
        counts.append({params.size() - optionalCount, params.size()});
        if (args) {
            return PlannedCall{*args, std::max(0, form.value(QLatin1String("timeoutMs")).toInt())};
        }
        problems.append(forms.size() == 1 ? problem : QStringLiteral("(%1): %2").arg(describeParams(params), problem));
    }
    *error = problems.join(QLatin1String("; "));
    return std::nullopt;
}

} // namespace PhosphorIpcCli
