// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "schematext.h"

#include "text.h"

#include <QJsonDocument>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QStringList>

namespace PhosphorIpcCli {

namespace {

// The value as JSON on one line, safe for a terminal.
QString jsonText(const QJsonValue& value)
{
    const QString list = jsonForTerminal(QJsonDocument(QJsonArray{value}), QJsonDocument::Compact);
    return list.sliced(1, list.size() - 2); // without the [ and the ]
}

// The allowed values and the range, or nothing.
QString limitsText(const QJsonObject& schema)
{
    QStringList parts;
    const QJsonArray allowed = schema.value(QLatin1String("enum")).toArray();
    if (!allowed.isEmpty()) {
        QStringList values;
        for (const QJsonValue& value : allowed) {
            values.append(sanitiseForSingleLine(valueWord(value)));
        }
        parts.append(QStringLiteral("one of: %1").arg(values.join(QLatin1String(", "))));
    }
    const QJsonValue minimum = schema.value(QLatin1String("minimum"));
    const QJsonValue maximum = schema.value(QLatin1String("maximum"));
    if (minimum.isDouble() && maximum.isDouble()) {
        parts.append(QStringLiteral("from %1 to %2").arg(jsonText(minimum), jsonText(maximum)));
    } else if (minimum.isDouble()) {
        parts.append(QStringLiteral("at least %1").arg(jsonText(minimum)));
    } else if (maximum.isDouble()) {
        parts.append(QStringLiteral("at most %1").arg(jsonText(maximum)));
    }
    return parts.join(QLatin1String("; "));
}

void writeLine(QTextStream& out, int indent, const QString& text)
{
    if (!text.isEmpty()) {
        out << QString(indent, QLatin1Char(' ')) << text << "\n";
    }
}

void writeParams(QTextStream& out, const QJsonObject& entry)
{
    const QJsonArray params = entry.value(QLatin1String("params")).toArray();
    if (params.isEmpty()) {
        return;
    }
    out << "\nArguments:\n";
    for (const QJsonValue& value : params) {
        const QJsonObject param = value.toObject();
        writeLine(out, 2, nameOf(param) + QLatin1String(": ") + paramFacts(param));
        writeLine(out, 6, textOf(param, "description"));
    }
}

void writeResult(QTextStream& out, const QJsonObject& function)
{
    // A function without "returns" answers with nothing.
    if (!function.contains(QLatin1String("returns"))) {
        return;
    }
    const QJsonObject returns = function.value(QLatin1String("returns")).toObject();
    out << "\nResult: " << typeText(returns) << "\n";
    writeLine(out, 2, textOf(returns, "description"));
    const QJsonArray fields = returns.value(QLatin1String("fields")).toArray();
    for (const QJsonValue& value : fields) {
        const QJsonObject field = value.toObject();
        writeLine(out, 2, nameOf(field) + QLatin1String(": ") + paramFacts(field));
        writeLine(out, 6, textOf(field, "description"));
    }
}

void writeErrors(QTextStream& out, const QJsonObject& function)
{
    const QJsonArray errors = function.value(QLatin1String("errors")).toArray();
    if (errors.isEmpty()) {
        return;
    }
    out << "\nErrors:\n";
    for (const QJsonValue& value : errors) {
        const QJsonObject error = value.toObject();
        writeLine(out, 2, textOf(error, "code"));
        writeLine(out, 6, textOf(error, "description"));
    }
}

QString effectText(const QString& effect)
{
    if (effect == QLatin1String("saved")) {
        return QStringLiteral("The value is saved.");
    }
    return effect == QLatin1String("temporary") ? QStringLiteral("The value is temporary.") : QString();
}

QString lockText(const QString& lockClass)
{
    if (lockClass == QLatin1String("refused")) {
        return QStringLiteral("While the session is locked, the call fails.");
    }
    if (lockClass == QLatin1String("reduced")) {
        return QStringLiteral("While the session is locked, the function does less.");
    }
    return lockClass == QLatin1String("allowed")
        ? QStringLiteral("The function also works while the session is locked.")
        : QString();
}

void writeList(QTextStream& out, const char* title, const QJsonArray& entries)
{
    if (entries.isEmpty()) {
        return;
    }
    out << "\n" << title << ":\n";
    for (const QJsonValue& value : entries) {
        const QJsonObject entry = value.toObject();
        writeLine(out, 2, sanitiseForSingleLine(signature(entry)));
        writeLine(out, 6, textOf(entry, "description"));
    }
}

} // namespace

QString textOf(const QJsonObject& object, const char* key)
{
    return sanitiseForSingleLine(object.value(QLatin1String(key)).toString());
}

QString nameOf(const QJsonObject& object)
{
    const QString name = textOf(object, "name");
    return name.isEmpty() ? QStringLiteral("?") : name;
}

QString typeText(const QJsonObject& schema)
{
    const QString type = textOf(schema, "type");
    if (type.isEmpty()) {
        return QStringLiteral("any value");
    }
    const QString itemType = textOf(schema.value(QLatin1String("items")).toObject(), "type");
    return itemType.isEmpty() ? type : QStringLiteral("%1 of %2").arg(type, itemType);
}

QString paramFacts(const QJsonObject& param)
{
    QString text = typeText(param);
    const QString unit = textOf(param, "unit");
    if (!unit.isEmpty()) {
        text += QStringLiteral(" in %1").arg(unit);
    }
    // For a list, the limits are those of each entry.
    const bool isList = param.value(QLatin1String("type")).toString() == QLatin1String("array");
    const QString limits = limitsText(isList ? param.value(QLatin1String("items")).toObject() : param);
    if (!limits.isEmpty()) {
        text += (isList ? QStringLiteral("; each ") : QStringLiteral("; ")) + limits;
    }
    if (param.contains(QLatin1String("default"))) {
        text += QStringLiteral("; default %1").arg(jsonText(param.value(QLatin1String("default"))));
    } else if (canLeaveOut(param)) {
        text += QStringLiteral("; optional");
    }
    if (param.value(QLatin1String("private")).toBool()) {
        text += QStringLiteral("; not in a reduced answer");
    }
    return text;
}

QStringList functionNotes(const QJsonObject& function)
{
    QStringList notes{effectText(function.value(QLatin1String("effect")).toString()),
                      lockText(function.value(QLatin1String("lockClass")).toString())};
    const double seconds = function.value(QLatin1String("timeoutMs")).toDouble() / 1000;
    if (seconds > 0) {
        notes.append(QStringLiteral("The answer can take %1 seconds.").arg(seconds));
    }
    notes.removeAll(QString());
    return notes;
}

QJsonArray entriesNamed(const QJsonObject& schema, QLatin1StringView list, const QString& name)
{
    QJsonArray found;
    const QJsonArray entries = schema.value(list).toArray();
    for (const QJsonValue& entry : entries) {
        if (entry.toObject().value(QLatin1String("name")).toString() == name) {
            found.append(entry);
        }
    }
    return found;
}

bool canLeaveOut(const QJsonObject& param)
{
    return param.value(QLatin1String("optional")).toBool() || param.contains(QLatin1String("default"));
}

QString signature(const QJsonObject& entry)
{
    QString text = entry.value(QLatin1String("name")).toString();
    const QJsonArray params = entry.value(QLatin1String("params")).toArray();
    for (const QJsonValue& value : params) {
        const QJsonObject param = value.toObject();
        const QString name = param.value(QLatin1String("name")).toString();
        text += (canLeaveOut(param) ? QStringLiteral(" [%1]") : QStringLiteral(" <%1>"))
                    .arg(name.isEmpty() ? QStringLiteral("?") : name);
    }
    return text;
}

QString valueWord(const QJsonValue& value)
{
    if (value.isString()) {
        return value.toString();
    }
    const QString list = QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact));
    return list.sliced(1, list.size() - 2); // without the [ and the ]
}

void writeTarget(QTextStream& out, const QString& target, const QJsonObject& schema)
{
    out << sanitiseForSingleLine(target) << "\n";
    writeList(out, "Functions", schema.value(QLatin1String("functions")).toArray());
    writeList(out, "Events", schema.value(QLatin1String("signals")).toArray());
}

void writeFunction(QTextStream& out, const QString& target, const QJsonObject& function)
{
    out << sanitiseForSingleLine(target + QLatin1Char('.') + signature(function)) << "\n";
    writeLine(out, 2, textOf(function, "description"));
    writeParams(out, function);
    writeResult(out, function);
    writeErrors(out, function);

    const QStringList notes = functionNotes(function);
    if (!notes.isEmpty()) {
        out << "\n" << notes.join(QLatin1Char('\n')) << "\n";
    }
}

void writeEvent(QTextStream& out, const QString& program, const QString& target, const QJsonObject& event)
{
    out << sanitiseForSingleLine(target + QLatin1Char('.') + signature(event)) << "\n";
    writeLine(out, 2, textOf(event, "description"));
    writeParams(out, event);
    out << "\nAn event. '" << program << " subscribe " << sanitiseForSingleLine(target) << "." << nameOf(event)
        << "' prints it.\n";
    const QString query = textOf(event, "query");
    if (!query.isEmpty()) {
        out << "With --initial, the state comes from " << sanitiseForSingleLine(target) << "." << query << ".\n";
    }
}

} // namespace PhosphorIpcCli
