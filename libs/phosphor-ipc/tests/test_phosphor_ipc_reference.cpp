// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// IpcSchemaFile and the build tool phosphor-ipc-reference, which runs as a
// child process, as a build runs it. The schemas come from a router with
// tables that use every member. The last tests read the man page with groff,
// where it is installed.

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/IpcSchemaFile.h>

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>

using namespace PhosphorIpc;

namespace {

class Theme : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE void setMode(const QString& mode, bool save = false)
    {
        Q_UNUSED(mode)
        Q_UNUSED(save)
    }
    Q_INVOKABLE void setSizes(const QStringList& names, double size)
    {
        Q_UNUSED(names)
        Q_UNUSED(size)
    }
    Q_INVOKABLE QJsonObject status()
    {
        return {};
    }

Q_SIGNALS:
    void modeChanged(const QString& mode);
    void reset();
};

class Audio : public QObject
{
    Q_OBJECT
public:
    // Two overloads, without a table.
    Q_INVOKABLE int focus(int index)
    {
        return index;
    }
    Q_INVOKABLE int focus(const QString& output, int index)
    {
        return output.isEmpty() ? 0 : index;
    }
};

QList<IpcFunctionInfo> themeFunctions()
{
    return {{.name = QStringLiteral("setMode"),
             .lockClass = IpcLockClass::Refused,
             .timeoutMs = 1500,
             .description = QStringLiteral("Sets the mode."),
             .arguments = {{.name = QStringLiteral("mode"),
                            .description = QStringLiteral("The new mode."),
                            .allowedValues = {QStringLiteral("dark"), QStringLiteral("high|contrast")}},
                           {.name = QStringLiteral("save"),
                            .description = QStringLiteral("Whether it stays."),
                            .defaultValue = false}},
             .errors = {{.code = QStringLiteral("BUSY"), .description = QStringLiteral("A change runs.")}},
             .effect = IpcEffect::Temporary},
            {.name = QStringLiteral("setSizes"),
             .lockClass = IpcLockClass::Allowed,
             .description = QStringLiteral("Sets the sizes."),
             .arguments = {{.name = QStringLiteral("names"),
                            .description = QStringLiteral("The parts."),
                            .allowedValues = {QStringLiteral("bar"), QStringLiteral("dock")}},
                           {.name = QStringLiteral("size"),
                            .description = QStringLiteral("The size."),
                            .minimum = 0.5,
                            .maximum = 64,
                            .unit = QStringLiteral("px")}},
             .effect = IpcEffect::Saved},
            {.name = QStringLiteral("status"),
             .lockClass = IpcLockClass::Reduced,
             .description = QStringLiteral("Tells the mode."),
             .result = {.description = QStringLiteral("The state."),
                        .fields = {{.name = QStringLiteral("mode"),
                                    .description = QStringLiteral("The mode."),
                                    .type = QStringLiteral("string")},
                                   {.name = QStringLiteral("wallpaper"),
                                    .description = QStringLiteral("The file."),
                                    .type = QStringLiteral("string"),
                                    .isPrivate = true}}}}};
}

QList<IpcEventInfo> themeEvents()
{
    return {{.name = QStringLiteral("modeChanged"),
             .description = QStringLiteral("The mode is different."),
             .arguments = {{.name = QStringLiteral("mode"), .description = QStringLiteral("The new mode.")}},
             .query = QStringLiteral("status")}};
}

QJsonObject programObject()
{
    return {{QStringLiteral("name"), QStringLiteral("examplectl")},
            {QStringLiteral("title"), QStringLiteral("examplectl reference")},
            {QStringLiteral("summary"), QStringLiteral("control a running Example")},
            {QStringLiteral("introduction"), QStringLiteral("This page is for the writers of scripts.")},
            {QStringLiteral("project"), QStringLiteral("Example")},
            {QStringLiteral("copyright"), QStringLiteral("2026 Example Team")},
            {QStringLiteral("license"), QStringLiteral("CC0-1.0")}};
}

QJsonObject functionSchema(const QString& description)
{
    return {{QStringLiteral("name"), QStringLiteral("run")},
            {QStringLiteral("description"), description},
            {QStringLiteral("params"),
             QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("word")},
                                    {QStringLiteral("type"), QStringLiteral("string")},
                                    {QStringLiteral("description"), description}}}}};
}

QList<QJsonObject> schemasWith(const QString& description)
{
    return {{{QStringLiteral("target"), QStringLiteral("text")},
             {QStringLiteral("functions"), QJsonArray{functionSchema(description)}},
             {QStringLiteral("signals"), QJsonArray{}}}};
}

struct Result
{
    int exitCode = -1;
    QString out;
    QString err;
};

Result runProcess(const QString& program, const QStringList& args, const QProcessEnvironment& env,
                  const QByteArray& input = {})
{
    QProcess process;
    process.setProcessEnvironment(env);
    process.start(program, args);
    process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(20000) || process.exitStatus() != QProcess::NormalExit) {
        process.kill();
        process.waitForFinished();
        return {};
    }
    return {process.exitCode(), QString::fromUtf8(process.readAllStandardOutput()),
            QString::fromUtf8(process.readAllStandardError())};
}

// A folder with the two input files.
class Files
{
public:
    [[nodiscard]] QString path(const char* name) const
    {
        return m_dir.filePath(QLatin1String(name));
    }

    [[nodiscard]] bool write(const char* name, const QByteArray& bytes) const
    {
        QFile file(path(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }

    [[nodiscard]] QByteArray read(const char* name) const
    {
        QFile file(path(name));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    [[nodiscard]] bool writeInput(const QJsonObject& program, const QList<QJsonObject>& schemas) const
    {
        return write("program.json", QJsonDocument(program).toJson())
            && write("schemas.json", IpcSchemaFile::content(schemas));
    }

    // Runs the tool with no display, no runtime folder and no bus.
    [[nodiscard]] Result run(const QString& format, const QStringList& options = {}) const
    {
        QProcessEnvironment env;
        env.insert(QStringLiteral("PATH"), qEnvironmentVariable("PATH"));
        // A sanitizer and a build with its own Qt need them.
        for (const QString& name : {QStringLiteral("LD_LIBRARY_PATH"), QStringLiteral("ASAN_OPTIONS"),
                                    QStringLiteral("LSAN_OPTIONS"), QStringLiteral("UBSAN_OPTIONS")}) {
            if (qEnvironmentVariableIsSet(qPrintable(name))) {
                env.insert(name, qEnvironmentVariable(qPrintable(name)));
            }
        }
        return runProcess(QStringLiteral(PHOSPHOR_IPC_REFERENCE_TOOL),
                          QStringList{format, path("program.json"), path("schemas.json")} + options, env);
    }

private:
    QTemporaryDir m_dir;
};

// What a reader sees of a man page, on lines that do not wrap at the default
// width.
struct Rendered
{
    QString text;
    QString warnings;
};

Rendered render(const QString& page, int width = 2000)
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GROFF_NO_SGR"), QStringLiteral("1"));
    const Result result = runProcess(QStringLiteral("groff"),
                                     {QStringLiteral("-ww"), QStringLiteral("-man"), QStringLiteral("-Tutf8"),
                                      QStringLiteral("-P-c"), QStringLiteral("-rLL=%1n").arg(width)},
                                     env, page.toUtf8());
    // Bold and underlined characters are two characters with a backspace.
    static const QRegularExpression overstrike(QStringLiteral(".\\x08"));
    QString text = result.out;
    text.remove(overstrike);
    return {text, result.exitCode == 0 ? result.err : QStringLiteral("groff failed: ") + result.err};
}

bool hasGroff()
{
    return !QStandardPaths::findExecutable(QStringLiteral("groff")).isEmpty();
}

} // namespace

class TestPhosphorIpcReference : public QObject
{
    Q_OBJECT

private:
    static QList<QJsonObject> routerSchemas()
    {
        Theme theme;
        Audio audio;
        IpcRouter router;
        if (!router.registerTarget(QStringLiteral("theme"), &theme)
            || !router.registerTarget(QStringLiteral("audio"), &audio)) {
            return {};
        }
        router.setFunctionInfo(QStringLiteral("theme"), themeFunctions());
        router.setEventInfo(QStringLiteral("theme"), themeEvents());
        QList<QJsonObject> schemas;
        const QStringList targets = router.listTargets();
        for (const QString& target : targets) {
            schemas.append(router.schemaFor(target));
        }
        return schemas;
    }

private Q_SLOTS:
    void schemaFile()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("schemas.json"));
        QList<QJsonObject> schemas = routerSchemas();
        QCOMPARE(schemas.size(), 2);
        QVERIFY(IpcSchemaFile::check(path, schemas).error().contains(QStringLiteral("cannot read")));
        QVERIFY(IpcSchemaFile::write(path, schemas));
        QVERIFY(IpcSchemaFile::check(path, schemas));
        // The order of the targets makes no difference.
        std::ranges::reverse(schemas);
        QVERIFY(IpcSchemaFile::check(path, schemas));

        QList<QJsonObject> others{schemasWith(QStringLiteral("New."))};
        for (QJsonObject schema : std::as_const(schemas)) {
            if (schema.value(QLatin1String("target")).toString() == QLatin1String("theme")) {
                schema.insert(QStringLiteral("signals"), QJsonArray{});
                others.append(schema);
            }
        }
        const auto same = IpcSchemaFile::check(path, others);
        QVERIFY(!same);
        QVERIFY2(same.error().endsWith(QStringLiteral("differs from the program in: audio, text, theme")),
                 qPrintable(same.error()));

        const auto written = IpcSchemaFile::write(dir.filePath(QStringLiteral("none/schemas.json")), schemas);
        QVERIFY(!written);
        QVERIFY(written.error().startsWith(QStringLiteral("cannot write ")));
    }

    void markdownPage()
    {
        Files files;
        QJsonObject program = programObject();
        program.insert(QStringLiteral("description"), QJsonArray{QStringLiteral("Example has a socket.")});
        program.insert(QStringLiteral("environment"),
                       QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("EXAMPLE_SOCKET")},
                                              {QStringLiteral("description"), QStringLiteral("The socket.")}}});
        program.insert(QStringLiteral("exitCodes"),
                       QJsonArray{QJsonObject{{QStringLiteral("code"), 7},
                                              {QStringLiteral("description"), QStringLiteral("No example.")}}});
        program.insert(QStringLiteral("sections"),
                       QJsonArray{QJsonObject{
                           {QStringLiteral("title"), QStringLiteral("Limits")},
                           {QStringLiteral("content"),
                            QJsonArray{QJsonObject{{QStringLiteral("text"), QStringLiteral("Use `--quiet` here.")}},
                                       QJsonObject{{QStringLiteral("code"),
                                                    QJsonArray{QStringLiteral("examplectl list"),
                                                               QStringLiteral("  # *two*")}}}}}}});
        program.insert(QStringLiteral("seeAlso"),
                       QJsonArray{QJsonObject{{QStringLiteral("man"), QStringLiteral("example(1)")}},
                                  QJsonObject{{QStringLiteral("title"), QStringLiteral("Sessions")},
                                              {QStringLiteral("link"), QStringLiteral("session.md")}},
                                  QJsonObject{{QStringLiteral("title"), QStringLiteral("Effects")},
                                              {QStringLiteral("link"), QStringLiteral("effects.md")}}});
        QVERIFY(files.writeInput(program, routerSchemas()));
        const Result page = files.run(QStringLiteral("markdown"));
        QCOMPARE(page.err, QString());
        QCOMPARE(page.exitCode, 0);
        QVERIFY2(page.out.startsWith(QStringLiteral("<!-- SPDX-"
                                                    "FileCopyrightText: 2026 Example Team -->\n"
                                                    "<!-- SPDX-"
                                                    "License-Identifier: CC0-1.0 -->\n\n"
                                                    "# examplectl reference\n\n"
                                                    "This page is for the writers of scripts.\n\n")),
                 qPrintable(page.out));

        QStringList sections;
        const QStringList lines = page.out.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            if (line.startsWith(QLatin1String("## "))) {
                sections.append(line.sliced(3));
            }
        }
        QCOMPARE(sections,
                 (QStringList{QStringLiteral("Synopsis"), QStringLiteral("Description"), QStringLiteral("Commands"),
                              QStringLiteral("Options"), QStringLiteral("Functions and events"),
                              QStringLiteral("Exit codes"), QStringLiteral("Environment"), QStringLiteral("Limits"),
                              QStringLiteral("See also")}));

        const QStringList blocks{
            QStringLiteral("| `completion bash\\|zsh\\|fish` | Print the script that completes this program in the "
                           "shell. |\n"),
            // The targets are in the order of their names.
            QStringLiteral("### audio\n\n#### audio.focus\n\n```text\nexamplectl audio focus <index>\n```\n\n"
                           "| Argument | Value | Description |\n| --- | --- | --- |\n| `index` | integer |  |\n\n"
                           "Result: integer.\n\n#### audio.focus\n\n"),
            QStringLiteral("### theme\n\n#### theme.setMode\n\n```text\nexamplectl theme setMode <mode> [save]\n```\n\n"
                           "Sets the mode.\n\n"
                           "| Argument | Value | Description |\n| --- | --- | --- |\n"
                           "| `mode` | string; one of: dark, high\\|contrast | The new mode. |\n"
                           "| `save` | boolean; default false | Whether it stays. |\n\n"
                           "| Error | Meaning |\n| --- | --- |\n| `BUSY` | A change runs. |\n\n"
                           "The value is temporary. While the session is locked, the call fails. "
                           "The answer can take 1.5 seconds.\n\n"),
            QStringLiteral("| `names` | array of string; each one of: bar, dock | The parts. |\n"
                           "| `size` | number in px; from 0.5 to 64 | The size. |\n\n"
                           "The value is saved. The function also works while the session is locked.\n\n"),
            QStringLiteral("Result: object. The state.\n\n"
                           "| Field | Value | Description |\n| --- | --- | --- |\n"
                           "| `mode` | string | The mode. |\n"
                           "| `wallpaper` | string; not in a reduced answer | The file. |\n\n"
                           "While the session is locked, the function does less.\n\n"),
            QStringLiteral("#### theme.modeChanged\n\n```text\nexamplectl subscribe theme.modeChanged\n```\n\n"
                           "The mode is different.\n\n"),
            QStringLiteral("This is an event. With `--initial`, the state comes from `theme.status`.\n\n"),
            QStringLiteral("| `4` | No answer in time. The call can still run. |\n| `7` | No example. |\n\n"),
            QStringLiteral("| `EXAMPLE_SOCKET` | The socket. |\n\n"),
            QStringLiteral("## Limits\n\nUse `--quiet` here.\n\n```text\nexamplectl list\n  # *two*\n```\n\n"),
        };
        for (const QString& block : blocks) {
            QVERIFY2(page.out.contains(block), qPrintable(block + QStringLiteral("\nis not in\n") + page.out));
        }
        QVERIFY(page.out.endsWith(
            QStringLiteral("## See also\n\n- [Sessions](<session.md>)\n- [Effects](<effects.md>)\n")));
    }

    void manPage()
    {
        if (!hasGroff()) {
            QSKIP("groff is not installed");
        }
        Files files;
        QJsonObject program = programObject();
        program.insert(QStringLiteral("seeAlso"),
                       QJsonArray{QJsonObject{{QStringLiteral("man"), QStringLiteral("example(1)")}},
                                  QJsonObject{{QStringLiteral("man"), QStringLiteral("example(5)")}},
                                  QJsonObject{{QStringLiteral("title"), QStringLiteral("Sessions")},
                                              {QStringLiteral("link"), QStringLiteral("session.md")}}});
        QVERIFY(files.writeInput(program, routerSchemas()));
        const Result page = files.run(QStringLiteral("man"));
        QCOMPARE(page.err, QString());
        QCOMPARE(page.exitCode, 0);
        const Rendered rendered = render(page.out);
        QCOMPARE(rendered.warnings, QString());

        QStringList sections;
        const QStringList lines = rendered.text.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            if (!line.isEmpty() && !line.startsWith(QLatin1Char(' ')) && !line.contains(QStringLiteral("(1)"))) {
                sections.append(line);
            }
        }
        // The last line is the foot, with the name of the project.
        QVERIFY(!sections.isEmpty());
        QCOMPARE(
            sections,
            (QStringList{QStringLiteral("NAME"), QStringLiteral("SYNOPSIS"), QStringLiteral("DESCRIPTION"),
                         QStringLiteral("COMMANDS"), QStringLiteral("OPTIONS"), QStringLiteral("FUNCTIONS AND EVENTS"),
                         QStringLiteral("EXIT STATUS"), QStringLiteral("SEE ALSO")}));
        const QString text = rendered.text.simplified();
        const QStringList parts{
            QStringLiteral("examplectl - control a running Example"),
            QStringLiteral("examplectl theme setMode <mode> [save] Sets the mode. Arguments: "
                           "mode (string; one of: dark, high|contrast) The new mode. "
                           "save (boolean; default false) Whether it stays. Errors: BUSY A change runs. "
                           "The value is temporary."),
            QStringLiteral("size (number in px; from 0.5 to 64)"),
            QStringLiteral("wallpaper (string; not in a reduced answer) The file."),
            QStringLiteral("SEE ALSO example(1), example(5)"),
        };
        for (const QString& part : parts) {
            QVERIFY2(text.contains(part), qPrintable(part + QStringLiteral("\nis not in\n") + rendered.text));
        }
        QVERIFY(!text.contains(QStringLiteral("Sessions")));
    }

    // Many words are names, which a reader copies.
    void manPageCutsNoWord()
    {
        Files files;
        const QString text =
            QStringLiteral("Administrative configuration characteristics notwithstanding ").repeated(3).trimmed();
        QVERIFY(files.writeInput(programObject(), schemasWith(text)));
        const QString page = files.run(QStringLiteral("man")).out;
        // The groff of this machine needs only one of the pairs: HY and AD from version 1.24, the requests before it.
        QVERIFY(page.contains(QStringLiteral("\n.nr HY 0\n.ds AD l\n.nh\n.ad l\n.SH ")));
        if (!hasGroff()) {
            QSKIP("groff is not installed");
        }
        const Rendered rendered = render(page, 40);
        QCOMPARE(rendered.warnings, QString());
        QVERIFY(rendered.text.contains(QStringLiteral("characteristics\n")));
        QVERIFY2(!rendered.text.contains(QChar(0x2010)), qPrintable(rendered.text));
        // Two spaces between two words come from a justified line.
        static const QRegularExpression justified(QStringLiteral("configuration {2,}characteristics"));
        QVERIFY2(!rendered.text.contains(justified), qPrintable(rendered.text));
    }

    void samePageInEachRun()
    {
        Files files;
        QList<QJsonObject> schemas = routerSchemas();
        QVERIFY(files.writeInput(programObject(), schemas));
        for (const QString& format : {QStringLiteral("markdown"), QStringLiteral("man")}) {
            const QString page = files.run(format).out;
            QVERIFY(!page.isEmpty());
            // Another folder, and another order of the targets.
            Files others;
            QJsonArray reversed;
            for (const QJsonObject& schema : std::as_const(schemas)) {
                reversed.prepend(schema);
            }
            QVERIFY(others.write("program.json", files.read("program.json")));
            QVERIFY(others.write("schemas.json",
                                 QJsonDocument(QJsonObject{{QStringLiteral("schemas"), reversed}}).toJson()));
            QCOMPARE(others.run(format).out, page);
        }
    }

    void outputAndCheck()
    {
        Files files;
        QVERIFY(files.writeInput(programObject(), routerSchemas()));
        const QString path = files.path("page.md");
        const QString markdown = QStringLiteral("markdown");
        const QStringList check{QStringLiteral("--check"), path};
        Result result = files.run(markdown, check);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.err.contains(QStringLiteral("cannot read")));

        result = files.run(markdown, {QStringLiteral("--output"), path});
        QCOMPARE(result.exitCode, 0);
        QCOMPARE(result.out, QString());
        QCOMPARE(QString::fromUtf8(files.read("page.md")), files.run(markdown).out);
        QCOMPARE(files.run(markdown, check).exitCode, 0);

        QByteArray page = files.read("page.md");
        page.replace("Sets the mode.", "Sets a mode.");
        const qsizetype line = page.left(page.indexOf("Sets a mode.")).count('\n') + 1;
        QVERIFY(files.write("page.md", page));
        result = files.run(markdown, check);
        QCOMPARE(result.exitCode, 1);
        QVERIFY2(result.err.contains(QStringLiteral("in line %1:\n- Sets a mode.\n+ Sets the mode.\n").arg(line)),
                 qPrintable(result.err));
        QCOMPARE(files.read("page.md"), page);

        QCOMPARE(files.run(QStringLiteral("html")).exitCode, 2);
        QCOMPARE(files.run(markdown, {QStringLiteral("--bogus"), path}).exitCode, 2);
        QCOMPARE(files.run(markdown, {QStringLiteral("--check")}).exitCode, 2);
        QCOMPARE(files.run(markdown, {QString(), path}).exitCode, 2);
    }

    void disabledCommands()
    {
        Files files;
        QJsonObject program = programObject();
        program.insert(QStringLiteral("disabledCommands"),
                       QJsonArray{QStringLiteral("subscribe"), QStringLiteral("batch")});
        QVERIFY(files.writeInput(program, routerSchemas()));
        const QString page = files.run(QStringLiteral("markdown")).out;
        QVERIFY(page.contains(QStringLiteral("| `list [--all]` |")));
        QVERIFY(!page.contains(QStringLiteral("subscribe")));
        QVERIFY(!page.contains(QStringLiteral("batch")));
        QVERIFY(!page.contains(QStringLiteral("modeChanged")));
    }

    void wrongProgramFile_data()
    {
        QTest::addColumn<QString>("member");
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("problem");
        const auto row = [](const char* name, const char* member, const char* json, const char* problem) {
            QTest::newRow(name) << QString::fromLatin1(member) << QByteArray(json) << QString::fromLatin1(problem);
        };
        row("no name", "name", "", "needs the text \"name\"");
        row("empty summary", "summary", "\" \"", "needs the text \"summary\"");
        row("unknown", "sumary", "\"x\"", "has the unknown member \"sumary\"");
        row("description", "description", "\"x\"", "needs the list \"description\"");
        row("comment", "license", "\"x --> y\"", "has \"--\"");
        row("command", "disabledCommands", "[\"lst\"]", "disables \"lst\", which is no subcommand");
        row("variable", "environment", "[{\"name\": \"A\"}]", "environment[0] needs the text \"description\"");
        row("unknown inside", "environment", "[{\"name\": \"A\", \"description\": \"b\", \"c\": 1}]",
            "environment[0] has the unknown member \"c\"");
        row("no object", "environment", "[\"A\"]", "has an entry environment[0] that is no object");
        row("code", "exitCodes", "[{\"code\": \"5\", \"description\": \"b\"}]",
            "exitCodes[0] needs the number \"code\"");
        row("code twice", "exitCodes", "[{\"code\": 5, \"description\": \"a\"}, {\"code\": 5, \"description\": \"b\"}]",
            "exitCodes[1] has the code 5 again");
        row("both", "sections", "[{\"title\": \"A\", \"content\": [{\"text\": \"a\", \"code\": [\"b\"]}]}]",
            "content[0] needs one of \"text\" and \"code\"");
        row("empty section", "sections", "[{\"title\": \"A\", \"content\": []}]", "needs an entry in \"content\"");
        row("link", "seeAlso", "[{\"title\": \"A\"}]", "needs \"man\", or \"title\" with \"link\"");
    }

    void wrongProgramFile()
    {
        QFETCH(const QString, member);
        QFETCH(const QByteArray, json);
        QFETCH(const QString, problem);
        QJsonObject program = programObject();
        program.remove(member);
        if (!json.isEmpty()) {
            program.insert(member, QJsonDocument::fromJson("[" + json + "]").array().at(0));
        }
        Files files;
        QVERIFY(files.writeInput(program, routerSchemas()));
        const Result result = files.run(QStringLiteral("markdown"));
        QCOMPARE(result.exitCode, 1);
        QCOMPARE(result.out, QString());
        QVERIFY2(result.err.contains(problem), qPrintable(result.err));
    }

    void wrongSchemaFile()
    {
        Files files;
        QVERIFY(files.writeInput(programObject(), {}));
        const QList<std::pair<QByteArray, QString>> rows{
            {"{", QStringLiteral("at byte")},
            {"[]", QStringLiteral("is no JSON object")},
            {"{}", QStringLiteral("needs the list \"schemas\"")},
            {R"({"schemas": [{}]})", QStringLiteral("has a schema without a target")},
            {R"({"schemas": [{"target": "a"}, {"target": "a"}]})", QStringLiteral("has the target \"a\" twice")},
            {R"({"schemas": [{"target": "a", "functions": {"b": 1}}]})", QStringLiteral("\"functions\" is no list")},
            {R"({"schemas": [{"target": "a", "signals": ["b"]}]})", QStringLiteral("\"signals\" is no list")},
            {R"({"schemas": [{"target": "a", "functions": [{}]}]})", QStringLiteral("\"functions\" is no list")},
            {R"({"schemas": [{"target": "a", "functions": [{"name": "b", "params": 1}]}]})",
             QStringLiteral("\"params\" of b is no list")},
            {R"({"schemas": [{"target": "a", "functions": [{"name": "b", "errors": [{}]}]}]})",
             QStringLiteral("\"errors\" of b is no list")},
            {R"({"schemas": [{"target": "a", "functions": [{"name": "b", "returns": {"fields": [{}]}}]}]})",
             QStringLiteral("\"fields\" of b is no list")},
        };
        for (const auto& [json, problem] : rows) {
            QVERIFY(files.write("schemas.json", json));
            const Result result = files.run(QStringLiteral("man"));
            QCOMPARE(result.exitCode, 1);
            QVERIFY2(result.err.contains(problem), qPrintable(result.err));
        }
    }

    // One text as a paragraph and as a cell of a table.
    void markdownEscapes_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("paragraph");
        QTest::addColumn<QString>("cell");
        const auto row = [](const char* name, const char* text, const char* paragraph, const char* cell = nullptr) {
            QTest::newRow(name) << QString::fromUtf8(text) << QString::fromUtf8(paragraph)
                                << QString::fromUtf8(cell ? cell : paragraph);
        };
        row("emphasis", "a *b* _c_ ~d~", "a \\*b\\* \\_c\\_ \\~d\\~");
        row("inside a word", "snake_case_name", "snake_case_name");
        row("html", "<b> x > y", "\\<b\\> x \\> y");
        row("link", "[a](b) ![c](d)", "\\[a\\](b) !\\[c\\](d)");
        row("entity", "a &amp; b & c &#38; ?a=1&b=2", "a \\&amp; b & c \\&\\#38; ?a=1&b=2");
        row("backslash", "C:\\dir\\*", "C:\\\\dir\\\\\\*");
        row("pipe", "a|b", "a\\|b");
        row("math", "$a$", "\\$a\\$");
        row("code", "use `a|b *c*` now", "use `a|b *c*` now", "use `a\\|b *c*` now");
        row("one backtick", "a ` b", "a \\` b");
        row("two backticks", "a `` b", "a \\`\\` b");
        row("list", "- a", "\\- a", "- a");
        row("number", "12. a", "12\\. a", "12. a");
        row("heading", "# a", "\\# a");
        row("control", "a\nb\x1b", "a\\\\x0ab\\\\x1b");
        row("other scripts", "Größe 大", "Größe 大");
        // An escape would become a part of the address.
        row("address", "See https://a.org/~b/?c=*|d#e_, or (http://a.org).",
            "See <https://a.org/~b/?c=*|d#e_>, or (<http://a.org>).",
            "See <https://a.org/~b/?c=*\\|d#e_>, or (<http://a.org>).");
        row("address with a pair", "https://a.org/B_(c) (https://a.org/b_).",
            "<https://a.org/B_(c)> (<https://a.org/b_>).");
        row("address in brackets", "[https://a.org/~b]", "\\[<https://a.org/~b>\\]");
        row("address in quotes", "[\"https://a.org/x\",\"HTTPS://b.org/~y\"]",
            "\\[\"<https://a.org/x>\",\"<HTTPS://b.org/~y>\"\\]");
        row("address without a scheme", "www.a.org/~b|c.", "[www.a.org/\\~b\\|c](<http://www.a.org/~b|c>).",
            "[www.a.org/\\~b\\|c](<http://www.a.org/~b\\|c>).");
        row("no image", "Go!www.a.org", "Go\\![www.a.org](<http://www.a.org>)");
        row("no address", "xhttps://a* https://", "xhttps://a\\* https://");
    }

    void markdownEscapes()
    {
        QFETCH(const QString, text);
        QFETCH(const QString, paragraph);
        QFETCH(const QString, cell);
        Files files;
        QVERIFY(files.writeInput(programObject(), schemasWith(text)));
        const QString page = files.run(QStringLiteral("markdown")).out;
        QVERIFY2(page.contains(QStringLiteral("\n```\n\n%1\n\n| Argument").arg(paragraph)), qPrintable(page));
        QVERIFY2(page.contains(QStringLiteral("\n| `word` | string | %1 |\n").arg(cell)), qPrintable(page));
    }

    // The other places of a text: the titles, a block of code and the notice.
    void escapesOutsideOfDescriptions()
    {
        Files files;
        QJsonObject program = programObject();
        program.insert(QStringLiteral("copyright"), QStringLiteral("2025-2026 Łukasz"));
        program.insert(
            QStringLiteral("sections"),
            QJsonArray{QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Use `--quiet` *now*")},
                {QStringLiteral("content"),
                 QJsonArray{QJsonObject{{QStringLiteral("code"),
                                         QJsonArray{QStringLiteral("```"), QStringLiteral(".so x"),
                                                    QStringLiteral("'br"), QString(), QStringLiteral("a\\nb")}}}}}}});
        program.insert(
            QStringLiteral("seeAlso"),
            QJsonArray{QJsonObject{{QStringLiteral("title"), QStringLiteral("The `foo` [page] of https://a.org/~b")},
                                   {QStringLiteral("link"), QStringLiteral("a b<c>.md")}}});
        QVERIFY(files.writeInput(program, {}));
        const QString markdown = files.run(QStringLiteral("markdown")).out;
        QVERIFY(
            markdown.startsWith(QStringLiteral("<!-- SPDX-"
                                               "FileCopyrightText: 2025-2026 Łukasz -->\n")));
        QVERIFY2(markdown.contains(QStringLiteral("\n## Use `--quiet` \\*now\\*\n\n"
                                                  "````text\n```\n.so x\n'br\n\na\\nb\n````\n")),
                 qPrintable(markdown));
        QVERIFY2(
            markdown.endsWith(QStringLiteral("\n- [The `foo` \\[page\\] of https://a.org/\\~b](<a b\\<c\\>.md>)\n")),
            qPrintable(markdown));

        const QString man = files.run(QStringLiteral("man")).out;
        QVERIFY(std::ranges::all_of(man, [](QChar c) {
            return c.unicode() < 0x80;
        }));
        QVERIFY2(man.startsWith(QStringLiteral(".\\\" SPDX-"
                                               "FileCopyrightText: 2025-2026 \\[u0141]ukasz\n")),
                 qPrintable(man));
        QVERIFY2(man.contains(QStringLiteral("\n.SH \"USE \\-\\-quiet *NOW*\"\n")), qPrintable(man));
        if (!hasGroff()) {
            QSKIP("groff is not installed. The source is right, but no formatter read it.");
        }
        const Rendered rendered = render(man);
        QCOMPARE(rendered.warnings, QString());
        static const QRegularExpression indent(QStringLiteral("\n +"));
        QString text = rendered.text;
        text.replace(indent, QStringLiteral("\n"));
        QVERIFY2(text.contains(QStringLiteral("USE --quiet *NOW*\n```\n.so x\n'br\n\na\\nb\n")), qPrintable(text));
    }

    // A reader sees the text as the table has it.
    void manEscapes_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("shown");
        const auto row = [](const char* name, const char* text, const char* source, const char* shown = nullptr) {
            QTest::newRow(name) << QString::fromUtf8(text) << QString::fromUtf8(source)
                                << QString::fromUtf8(shown ? shown : text);
        };
        row("request", ".so /etc/hosts", "\\&.so /etc/hosts");
        row("quote", "'br a", "\\[aq]br a");
        row("backslash", "a\\fBb \\n(.f", "a\\[rs]fBb \\[rs]n(.f");
        row("hyphen", "--quiet -v", "\\-\\-quiet \\-v");
        row("ascii", "`x ^y ~z \"q\"", "\\[ga]x \\[ha]y \\[ti]z \\[dq]q\\[dq]");
        row("code", "use `a\\b -c` now", "use \\fBa\\[rs]b \\-c\\fR now", "use a\\b -c now");
        row("other scripts", "Größe → 大", "Gr\\[u00F6]\\[u00DF]e \\[u2192] \\[u5927]");
        row("beyond 16 bits", "a 😀", "a \\[u1F600]");
        row("control", "a\n.b", "a\\[rs]x0a.b", "a\\x0a.b");
    }

    void manEscapes()
    {
        QFETCH(const QString, text);
        QFETCH(const QString, source);
        QFETCH(const QString, shown);
        Files files;
        QVERIFY(files.writeInput(programObject(), schemasWith(text)));
        const QString page = files.run(QStringLiteral("man")).out;
        QVERIFY2(page.contains(QStringLiteral("\n.PP\n%1\n").arg(source)), qPrintable(page));
        QVERIFY(std::ranges::all_of(page, [](QChar c) {
            return c.unicode() < 0x80;
        }));
        if (!hasGroff()) {
            QSKIP("groff is not installed. The source is right, but no formatter read it.");
        }
        const Rendered rendered = render(page);
        QCOMPARE(rendered.warnings, QString());
        QVERIFY2(rendered.text.contains(QLatin1Char(' ') + shown + QLatin1Char('\n')), qPrintable(rendered.text));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcReference)
#include "test_phosphor_ipc_reference.moc"
