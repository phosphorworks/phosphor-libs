// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "reference.h"

#include "pagewriter.h"
#include "schematext.h"
#include "text.h"
#include "usage.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QLatin1String>
#include <QMap>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace PhosphorIpcCli {

namespace {

// Reads the members of an object, and keeps the first problem.
class Reader
{
public:
    Reader(const QJsonObject& object, const QString& where, QString& problem)
        : m_object(object)
        , m_where(where)
        , m_problem(problem)
    {
    }

    // A text on one line. Control characters come out as an escape.
    QString text(const QString& name, bool isRequired = false)
    {
        const QJsonValue value = take(name);
        if (value.isUndefined() && !isRequired) {
            return {};
        }
        const QString found = value.toString();
        if (!value.isString() || (isRequired && found.trimmed().isEmpty())) {
            fail(QStringLiteral("needs the text \"%1\"").arg(name));
        }
        return sanitiseForSingleLine(found);
    }

    std::optional<int> integer(const QString& name)
    {
        const QJsonValue value = take(name);
        const int number = value.toInt(-1);
        if (number < 0) {
            fail(QStringLiteral("needs the number \"%1\"").arg(name));
            return std::nullopt;
        }
        return number;
    }

    QJsonArray list(const QString& name, bool isRequired = false)
    {
        const QJsonValue value = take(name);
        if (!value.isArray() && (isRequired || !value.isUndefined())) {
            fail(QStringLiteral("needs the list \"%1\"").arg(name));
        }
        return value.toArray();
    }

    QStringList texts(const QString& name)
    {
        QStringList out;
        const QJsonArray values = list(name);
        for (const QJsonValue& value : values) {
            if (!value.isString()) {
                fail(QStringLiteral("has an entry in \"%1\" that is no text").arg(name));
            }
            out.append(sanitiseForSingleLine(value.toString()));
        }
        return out;
    }

    // Calls `read` with a reader for each object of the list.
    template<typename Read>
    void objects(const QString& name, const Read& read)
    {
        const QJsonArray values = list(name);
        for (qsizetype i = 0; i < values.size(); ++i) {
            const QString where = QStringLiteral("%1[%2]").arg(name).arg(i);
            if (!values.at(i).isObject()) {
                fail(QStringLiteral("has an entry %1 that is no object").arg(where));
                continue;
            }
            Reader reader(values.at(i).toObject(), where, m_problem);
            read(reader);
            reader.end();
        }
    }

    // A misspelled member would leave its text out of the page.
    void end()
    {
        if (!m_object.isEmpty()) {
            fail(QStringLiteral("has the unknown member \"%1\"").arg(m_object.constBegin().key()));
        }
    }

    void fail(const QString& problem)
    {
        if (m_problem.isEmpty()) {
            m_problem = QStringLiteral("%1 %2").arg(m_where, sanitiseForSingleLine(problem));
        }
    }

private:
    QJsonValue take(const QString& name)
    {
        return m_object.contains(name) ? m_object.take(name) : QJsonValue(QJsonValue::Undefined);
    }

    QJsonObject m_object;
    const QString m_where;
    QString& m_problem;
};

struct Block
{
    QString text;
    bool isCode = false;
};

struct Section
{
    QString title;
    QList<Block> blocks;
};

struct Link
{
    QString title;
    QString address;
};

struct ProgramText
{
    PageHead head;
    QStringList description;
    QStringList disabledCommands;
    QList<ListItem> environment;
    QMap<int, QString> exitCodes;
    QList<Section> sections;
    QList<Link> links;
    QStringList manPages;
};

QString codeLines(Reader& reader)
{
    return reader.texts(QStringLiteral("code")).join(QLatin1Char('\n'));
}

Section readSection(Reader& reader)
{
    Section section;
    section.title = reader.text(QStringLiteral("title"), true);
    reader.objects(QStringLiteral("content"), [&section](Reader& block) {
        const QString text = block.text(QStringLiteral("text"));
        const QString code = codeLines(block);
        if (text.isEmpty() == code.isEmpty()) {
            block.fail(QStringLiteral("needs one of \"text\" and \"code\""));
        }
        section.blocks.append({text.isEmpty() ? code : text, text.isEmpty()});
    });
    if (section.blocks.isEmpty()) {
        reader.fail(QStringLiteral("needs an entry in \"content\""));
    }
    return section;
}

std::expected<ProgramText, QString> readProgram(const QJsonObject& object)
{
    QString problem;
    Reader reader(object, QStringLiteral("the program file"), problem);
    ProgramText program;
    PageHead& head = program.head;
    head.name = reader.text(QStringLiteral("name"), true);
    head.summary = reader.text(QStringLiteral("summary"), true);
    head.introduction = reader.text(QStringLiteral("introduction"), true);
    head.title = reader.text(QStringLiteral("title"), true);
    head.project = reader.text(QStringLiteral("project"), true);
    head.copyright = reader.text(QStringLiteral("copyright"), true);
    head.license = reader.text(QStringLiteral("license"), true);
    if (head.copyright.contains(QLatin1String("--")) || head.license.contains(QLatin1String("--"))) {
        reader.fail(QStringLiteral("has \"--\" in its copyright or its license, which ends a comment"));
    }
    program.description = reader.texts(QStringLiteral("description"));
    program.disabledCommands = reader.texts(QStringLiteral("disabledCommands"));
    for (const QString& command : std::as_const(program.disabledCommands)) {
        if (!isCommand(command)) {
            reader.fail(QStringLiteral("disables \"%1\", which is no subcommand").arg(command));
        }
    }
    reader.objects(QStringLiteral("environment"), [&program](Reader& entry) {
        const QString name = entry.text(QStringLiteral("name"), true);
        program.environment.append({name, {}, entry.text(QStringLiteral("description"), true)});
    });
    for (const ExitCodeEntry& entry : usageOfExitCodes()) {
        program.exitCodes.insert(entry.code, QString::fromLatin1(entry.text));
    }
    QSet<int> givenCodes;
    reader.objects(QStringLiteral("exitCodes"), [&program, &givenCodes](Reader& entry) {
        const std::optional<int> code = entry.integer(QStringLiteral("code"));
        if (code && givenCodes.contains(*code)) {
            entry.fail(QStringLiteral("has the code %1 again").arg(*code));
        }
        givenCodes.insert(code.value_or(0));
        program.exitCodes.insert(code.value_or(0), entry.text(QStringLiteral("description"), true));
    });
    reader.objects(QStringLiteral("sections"), [&program](Reader& entry) {
        program.sections.append(readSection(entry));
    });
    reader.objects(QStringLiteral("seeAlso"), [&program](Reader& entry) {
        const QString manPage = entry.text(QStringLiteral("man"));
        const QString title = entry.text(QStringLiteral("title"));
        const QString address = entry.text(QStringLiteral("link"));
        if (title.isEmpty() != address.isEmpty() || (manPage.isEmpty() && title.isEmpty())) {
            entry.fail(QStringLiteral("needs \"man\", or \"title\" with \"link\""));
        }
        if (!manPage.isEmpty()) {
            program.manPages.append(manPage);
        }
        if (!title.isEmpty()) {
            program.links.append({title, address});
        }
    });
    reader.end();
    if (!problem.isEmpty()) {
        return std::unexpected(problem);
    }
    return program;
}

// Whether the member is absent or a list of objects, each with a text in the
// member `key`. Without a key, an object needs none.
bool isListOfObjects(const QJsonObject& object, const char* member, const char* key)
{
    const QJsonValue value = object.value(QLatin1String(member));
    const QJsonArray list = value.toArray();
    return (value.isUndefined() || value.isArray()) && std::ranges::all_of(list, [key](const QJsonValue& entry) {
               return entry.isObject() && (!key || !entry.toObject().value(QLatin1String(key)).toString().isEmpty());
           });
}

// The problem of a schema that would leave a part out of the page.
QString problemOf(const QJsonObject& schema)
{
    for (const char* member : {"functions", "signals"}) {
        if (!isListOfObjects(schema, member, "name")) {
            return QStringLiteral("\"%1\" is no list of objects with a \"name\"").arg(QLatin1String(member));
        }
        const QJsonArray entries = schema.value(QLatin1String(member)).toArray();
        for (const QJsonValue& value : entries) {
            const QJsonObject entry = value.toObject();
            const QString name = nameOf(entry);
            // A declaration can leave out the name of a parameter.
            if (!isListOfObjects(entry, "params", nullptr)) {
                return QStringLiteral("\"params\" of %1 is no list of objects").arg(name);
            }
            if (!isListOfObjects(entry, "errors", "code")) {
                return QStringLiteral("\"errors\" of %1 is no list of objects with a \"code\"").arg(name);
            }
            if (!isListOfObjects(entry.value(QLatin1String("returns")).toObject(), "fields", "name")) {
                return QStringLiteral("\"fields\" of %1 is no list of objects with a \"name\"").arg(name);
            }
        }
    }
    return {};
}

std::expected<QList<QJsonObject>, QString> readSchemas(const QJsonObject& object)
{
    QMap<QString, QJsonObject> schemas;
    const QJsonValue list = object.value(QLatin1String("schemas"));
    if (!list.isArray()) {
        return std::unexpected(QStringLiteral("the schema file needs the list \"schemas\""));
    }
    const QJsonArray entries = list.toArray();
    for (const QJsonValue& value : entries) {
        const QJsonObject schema = value.toObject();
        const QString target = schema.value(QLatin1String("target")).toString();
        if (target.isEmpty()) {
            return std::unexpected(QStringLiteral("the schema file has a schema without a target"));
        }
        if (schemas.contains(target)) {
            return std::unexpected(
                QStringLiteral("the schema file has the target \"%1\" twice").arg(sanitiseForSingleLine(target)));
        }
        const QString problem = problemOf(schema);
        if (!problem.isEmpty()) {
            return std::unexpected(QStringLiteral("the schema of the target \"%1\" is wrong: %2")
                                       .arg(sanitiseForSingleLine(target), problem));
        }
        schemas.insert(target, schema);
    }
    return schemas.values();
}

QList<ListItem> usageItems(std::span<const UsageEntry> entries, const QStringList& disabledCommands)
{
    QList<ListItem> items;
    for (const UsageEntry& entry : entries) {
        if (isEnabled(entry, disabledCommands)) {
            items.append({QString::fromLatin1(entry.syntax), {}, QString::fromLatin1(entry.text)});
        }
    }
    return items;
}

void writeUsage(PageWriter& page, const ProgramText& program)
{
    page.section(QStringLiteral("Synopsis"));
    page.code(QStringLiteral("%1 [--socket PATH] TARGET FUNCTION [VALUE...] [options]\n"
                             "%1 [--socket PATH] COMMAND [args]")
                  .arg(program.head.name));
    page.section(QStringLiteral("Description"));
    for (const QString& paragraph : program.description) {
        page.paragraph(paragraph);
    }
    page.paragraph(QString::fromLatin1(usageOfCall()));
    const QList<ListItem> commands = usageItems(usageOfSubcommands(), program.disabledCommands);
    if (!commands.isEmpty()) {
        page.section(QStringLiteral("Commands"));
        page.list({.term = QStringLiteral("Command"), .text = QStringLiteral("Meaning")}, commands);
    }
    page.section(QStringLiteral("Options"));
    for (const UsageGroup& group : usageOfOptions()) {
        const QList<ListItem> options = usageItems(group.entries, program.disabledCommands);
        if (!options.isEmpty()) {
            page.part(QString::fromLatin1(group.title));
            page.list({.term = QStringLiteral("Option"), .text = QStringLiteral("Meaning")}, options);
        }
    }
}

QList<ListItem> schemaItems(const QJsonArray& values)
{
    QList<ListItem> items;
    for (const QJsonValue& value : values) {
        const QJsonObject object = value.toObject();
        items.append({nameOf(object), paramFacts(object), textOf(object, "description")});
    }
    return items;
}

// A paragraph for the description, when the schema has one.
void writeDescription(PageWriter& page, const QJsonObject& entry)
{
    const QString description = textOf(entry, "description");
    if (!description.isEmpty()) {
        page.paragraph(description);
    }
}

void writeArguments(PageWriter& page, const QJsonObject& entry)
{
    const QList<ListItem> arguments = schemaItems(entry.value(QLatin1String("params")).toArray());
    if (!arguments.isEmpty()) {
        page.list({.label = QStringLiteral("Arguments"),
                   .term = QStringLiteral("Argument"),
                   .facts = QStringLiteral("Value"),
                   .text = QStringLiteral("Description")},
                  arguments);
    }
}

void writeFunctionEntry(PageWriter& page, const QString& program, const QString& target, const QJsonObject& function)
{
    page.entry(target + QLatin1Char('.') + nameOf(function),
               sanitiseForSingleLine(QStringLiteral("%1 %2 %3").arg(program, target, signature(function))));
    writeDescription(page, function);
    writeArguments(page, function);
    if (function.contains(QLatin1String("returns"))) {
        const QJsonObject returns = function.value(QLatin1String("returns")).toObject();
        const QString description = textOf(returns, "description");
        page.paragraph(QStringLiteral("Result: %1.").arg(typeText(returns))
                       + (description.isEmpty() ? QString() : QLatin1Char(' ') + description));
        const QList<ListItem> fields = schemaItems(returns.value(QLatin1String("fields")).toArray());
        if (!fields.isEmpty()) {
            page.list({.label = QStringLiteral("Fields"),
                       .term = QStringLiteral("Field"),
                       .facts = QStringLiteral("Value"),
                       .text = QStringLiteral("Description")},
                      fields);
        }
    }
    QList<ListItem> errors;
    const QJsonArray errorList = function.value(QLatin1String("errors")).toArray();
    for (const QJsonValue& value : errorList) {
        const QJsonObject error = value.toObject();
        errors.append({textOf(error, "code"), {}, textOf(error, "description")});
    }
    if (!errors.isEmpty()) {
        page.list(
            {.label = QStringLiteral("Errors"), .term = QStringLiteral("Error"), .text = QStringLiteral("Meaning")},
            errors);
    }
    const QStringList notes = functionNotes(function);
    if (!notes.isEmpty()) {
        page.paragraph(notes.join(QLatin1Char(' ')));
    }
}

void writeEventEntry(PageWriter& page, const QString& program, const QString& target, const QJsonObject& event)
{
    const QString name = target + QLatin1Char('.') + nameOf(event);
    page.entry(name, sanitiseForSingleLine(QStringLiteral("%1 subscribe %2").arg(program, name)));
    writeDescription(page, event);
    writeArguments(page, event);
    const QString query = textOf(event, "query");
    page.paragraph(query.isEmpty() ? QStringLiteral("This is an event.")
                                   : QStringLiteral("This is an event. With `--initial`, the state comes from `%1.%2`.")
                                         .arg(sanitiseForSingleLine(target), query));
}

void writeTargets(PageWriter& page, const ProgramText& program, const QList<QJsonObject>& schemas)
{
    if (schemas.isEmpty()) {
        return;
    }
    page.section(QStringLiteral("Functions and events"));
    const bool hasEvents = !program.disabledCommands.contains(QLatin1String("subscribe"));
    for (const QJsonObject& schema : schemas) {
        const QString target = schema.value(QLatin1String("target")).toString();
        page.part(sanitiseForSingleLine(target));
        const QJsonArray functions = schema.value(QLatin1String("functions")).toArray();
        for (const QJsonValue& function : functions) {
            writeFunctionEntry(page, program.head.name, target, function.toObject());
        }
        if (!hasEvents) {
            continue;
        }
        const QJsonArray events = schema.value(QLatin1String("signals")).toArray();
        for (const QJsonValue& event : events) {
            writeEventEntry(page, program.head.name, target, event.toObject());
        }
    }
}

void writeEnd(PageWriter& page, const ProgramText& program, PageFormat format)
{
    // man-pages(7) gives this section its name.
    page.section(format == PageFormat::Man ? QStringLiteral("Exit status") : QStringLiteral("Exit codes"));
    QList<ListItem> codes;
    for (auto it = program.exitCodes.cbegin(); it != program.exitCodes.cend(); ++it) {
        codes.append({QString::number(it.key()), {}, it.value()});
    }
    page.list({.term = QStringLiteral("Code"), .text = QStringLiteral("Meaning")}, codes);
    if (!program.environment.isEmpty()) {
        page.section(QStringLiteral("Environment"));
        page.list({.term = QStringLiteral("Variable"), .text = QStringLiteral("Meaning")}, program.environment);
    }
    for (const Section& section : program.sections) {
        page.section(section.title);
        for (const Block& block : section.blocks) {
            if (block.isCode) {
                page.code(block.text);
            } else {
                page.paragraph(block.text);
            }
        }
    }
    if (format == PageFormat::Man ? program.manPages.isEmpty() : program.links.isEmpty()) {
        return;
    }
    page.section(QStringLiteral("See also"));
    if (format == PageFormat::Man) {
        page.paragraph(QLatin1Char('`') + program.manPages.join(QLatin1String("`, `")) + QLatin1Char('`'));
        return;
    }
    for (const Link& link : program.links) {
        page.link(link.title, link.address);
    }
}

} // namespace

std::expected<QString, QString> referencePage(const QJsonObject& programObject, const QJsonObject& schemaObject,
                                              PageFormat format)
{
    const std::expected<ProgramText, QString> program = readProgram(programObject);
    if (!program) {
        return std::unexpected(program.error());
    }
    const std::expected<QList<QJsonObject>, QString> schemas = readSchemas(schemaObject);
    if (!schemas) {
        return std::unexpected(schemas.error());
    }
    const std::unique_ptr<PageWriter> page =
        format == PageFormat::Man ? manWriter(program->head) : markdownWriter(program->head);
    writeUsage(*page, *program);
    writeTargets(*page, *program, *schemas);
    writeEnd(*page, *program, format);
    return page->finish();
}

} // namespace PhosphorIpcCli
