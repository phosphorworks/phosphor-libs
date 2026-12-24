// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "output.h"

#include "subcommands.h"

#include <QCborValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QLocale>
#include <QTextStream>

#include <cmath>
#include <cstdio>
#include <limits>

namespace PhosphorIpcCli {

namespace {

QString numberText(const QJsonValue& value)
{
    // A double would round an integer above 2^53.
    const QCborValue number = QCborValue::fromJsonValue(value);
    if (number.isInteger()) {
        return QString::number(number.toInteger());
    }
    // A whole double has no ".0" and no exponent. The range check comes
    // before the cast, which has no defined result outside of qint64.
    const double real = value.toDouble();
    constexpr double Int64Min = static_cast<double>(std::numeric_limits<qint64>::min());
    constexpr double Int64Max = 9223372036854775808.0; // 2^63, one past max
    if (std::isfinite(real) && real >= Int64Min && real < Int64Max
        && real == static_cast<double>(static_cast<qint64>(real))) {
        return QString::number(static_cast<qint64>(real));
    }
    return QString::number(real, 'g', QLocale::FloatingPointShortest);
}

QJsonDocument document(const QJsonValue& value)
{
    return value.isObject() ? QJsonDocument(value.toObject()) : QJsonDocument(value.toArray());
}

// The text of a value that is no object, array or string.
QString plainText(const QJsonValue& value)
{
    if (value.isBool()) {
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    }
    return value.isDouble() ? numberText(value) : QStringLiteral("null");
}

} // namespace

bool stripOutputFlags(QStringList& words, Output* output, QString* error)
{
    const QString path = stripOption(words, QLatin1StringView("--field"), {}, QLatin1StringView("path"), error);
    if (!error->isEmpty()) {
        return false;
    }
    if (!path.isEmpty()) {
        output->field = path.split(QLatin1Char('.'));
        if (output->field.contains(QString())) {
            *error = QStringLiteral("--field expects names and indexes with dots between them, got '%1'").arg(path);
            return false;
        }
    }
    for (qsizetype i = 0; i < words.size() && words.at(i) != QLatin1String("--");) {
        if (words.at(i) == QLatin1String("--compact")) {
            output->compact = true;
        } else if (words.at(i) == QLatin1String("--quiet")) {
            output->quiet = true;
        } else {
            ++i;
            continue;
        }
        words.removeAt(i);
    }
    return true;
}

std::optional<QJsonValue> valueAt(const QJsonValue& value, const QStringList& path)
{
    QJsonValue part = value;
    for (const QString& name : path) {
        if (part.isObject()) {
            const QJsonObject object = part.toObject();
            const auto member = object.constFind(name);
            if (member == object.constEnd()) {
                return std::nullopt;
            }
            part = member.value();
        } else {
            // An index has only digits: no sign and no space.
            bool isIndex = false;
            const qlonglong index = name.toLongLong(&isIndex);
            const QJsonArray array = part.toArray();
            if (!isIndex || !name.front().isDigit() || index >= array.size()) {
                return std::nullopt;
            }
            part = array.at(static_cast<qsizetype>(index));
        }
    }
    return part;
}

bool isWritten(QTextStream& out)
{
    out.flush();
    return std::ferror(stdout) == 0;
}

int failOutput(const QString& command)
{
    return failWith(command, QStringLiteral("cannot write the output"), ExitError);
}

int printResult(const QJsonValue& result, const Output& output, const QString& command)
{
    const std::optional<QJsonValue> value = valueAt(result, output.field);
    if (!value) {
        return failWith(command,
                        QStringLiteral("the result has no field '%1'").arg(output.field.join(QLatin1Char('.'))),
                        ExitError);
    }
    // Null is also the result of a function that returns nothing.
    if (output.quiet || value->isNull()) {
        return ExitSuccess;
    }
    QTextStream out(stdout);
    if (value->isObject() || value->isArray()) {
        out << jsonForTerminal(document(*value), output.compact ? QJsonDocument::Compact : QJsonDocument::Indented);
        if (output.compact) {
            out << "\n";
        }
    } else if (value->isString()) {
        // Without quotes, which is easier to pipe.
        out << sanitiseForTerminal(value->toString()) << "\n";
    } else {
        out << plainText(*value) << "\n";
    }
    return isWritten(out) ? ExitSuccess : failOutput(command);
}

bool printEvent(const QJsonObject& event, const Output& output)
{
    const std::optional<QJsonValue> value = valueAt(event, output.field);
    if (!value || output.quiet) {
        return true;
    }
    QTextStream out(stdout);
    if (value->isObject() || value->isArray()) {
        out << jsonForTerminal(document(*value), QJsonDocument::Compact);
    } else {
        out << (value->isString() ? sanitiseForSingleLine(value->toString()) : plainText(*value));
    }
    out << "\n";
    return isWritten(out);
}

} // namespace PhosphorIpcCli
