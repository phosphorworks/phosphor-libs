// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// What the function table and the event table of a target add to its schema,
// and the list of what they do not describe.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcEngine.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/IpcSchemaGenerator.h>
#include <PhosphorIpc/IpcTarget.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <QVariant>
#include <QVariantList>

#include <memory>
#include <optional>

using namespace PhosphorIpc;
using PhosphorIpcTests::roundtrip;
using PhosphorIpcTests::RouterFixture;

namespace {

class Output : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE bool setScale(const QString& output, double scale = 1, const QStringList& modes = {})
    {
        return !output.isEmpty() && scale > 0 && modes.isEmpty();
    }
    // Two overloads that the author wrote, and no default argument.
    Q_INVOKABLE void focus()
    {
    }
    Q_INVOKABLE void focus(int index)
    {
        Q_UNUSED(index)
    }
    // Stands for a method that defers its reply.
    Q_INVOKABLE void windows()
    {
    }
    // A type without a JSON form, and a parameter without a name.
    Q_INVOKABLE void open(const QUrl& link, int)
    {
        Q_UNUSED(link)
    }

Q_SIGNALS:
    void changed(const QString& output, bool isOn = true);
};

// The base has a default argument, and the derived class hides the name.
class Laptop : public Output
{
    Q_OBJECT
public:
    Q_INVOKABLE void setScale(int percent)
    {
        Q_UNUSED(percent)
    }
};

// The signal of a property, and an overload that the author wrote as an event.
class Level : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int level MEMBER level NOTIFY changed)
public:
    int level = 0;

Q_SIGNALS:
    void changed();
    void changed(const QString& reason);
};

QList<IpcFunctionInfo> functionTable()
{
    return {
        {.name = QStringLiteral("setScale"),
         .lockClass = IpcLockClass::Refused,
         .timeoutMs = 700,
         .description = QStringLiteral("Sets the scale of an output."),
         .arguments = {{.name = QStringLiteral("modes"),
                        .description = QStringLiteral("The modes to keep."),
                        .allowedValues = {QStringLiteral("a"), QStringLiteral("b")}},
                       {.name = QStringLiteral("scale"),
                        .description = QStringLiteral("The scale."),
                        .defaultValue = 1,
                        .minimum = 0.5,
                        .maximum = 4,
                        .unit = QStringLiteral("x")},
                       {.name = QStringLiteral("output"), .description = QStringLiteral("The name of the output.")}},
         .result = {.description = QStringLiteral("Whether the output changed.")},
         .errors = {{.code = QStringLiteral("NO_OUTPUT"), .description = QStringLiteral("The output is gone.")}},
         .effect = IpcEffect::Temporary},
        {.name = QStringLiteral("focus"), .description = QStringLiteral("Focuses an output.")},
        {.name = QStringLiteral("windows"),
         .lockClass = IpcLockClass::Reduced,
         .description = QStringLiteral("Lists the windows."),
         .result = {.type = QStringLiteral("array"),
                    .fields = {{.name = QStringLiteral("id"), .type = QStringLiteral("string")},
                               {.name = QStringLiteral("title"),
                                .description = QStringLiteral("The title."),
                                .isPrivate = true}}}},
        {.name = QStringLiteral("nothing"), .description = QStringLiteral("The target does not have it.")},
    };
}

QList<IpcEventInfo> eventTable()
{
    return {{.name = QStringLiteral("changed"),
             .description = QStringLiteral("An output changed."),
             .arguments = {{.name = QStringLiteral("output"), .description = QStringLiteral("Its name.")},
                           {.name = QStringLiteral("isOn"), .description = QStringLiteral("Whether it is on.")}},
             .query = QStringLiteral("windows")}};
}

// The entries with the name in "functions" or "signals".
QJsonArray entries(const QJsonObject& schema, const char* list, const QString& name)
{
    QJsonArray found;
    const QJsonArray methods = schema.value(QLatin1String(list)).toArray();
    for (const QJsonValue& method : methods) {
        if (method.toObject().value(QLatin1String("name")).toString() == name) {
            found.append(method);
        }
    }
    return found;
}

QJsonArray json(const char* text)
{
    return QJsonDocument::fromJson(text).array();
}

} // namespace

class TestPhosphorIpcTables : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        qmlRegisterType<IpcTarget>("PhosphorIpcTest", 1, 0, "IpcTarget");
    }

    void defaultArgumentsAreOneFunction()
    {
        const Output output;
        const QJsonObject schema = IpcSchemaGenerator::schemaFor(QStringLiteral("output"), &output);
        // No table, so nothing but the declaration.
        QCOMPARE(entries(schema, "functions", QStringLiteral("setScale")),
                 json(R"([{"name": "setScale", "returns": {"type": "boolean"}, "params": [
            {"name": "output", "type": "string"},
            {"name": "scale", "type": "number", "optional": true},
            {"name": "modes", "type": "array", "items": {"type": "string"}, "optional": true}]}])"));
        QCOMPARE(entries(schema, "functions", QStringLiteral("focus")).size(), 2);
        QCOMPARE(entries(schema, "signals", QStringLiteral("changed")), json(R"([{"name": "changed", "params": [
            {"name": "output", "type": "string"}, {"name": "isOn", "type": "boolean", "optional": true}]}])"));

        const Laptop laptop;
        QCOMPARE(entries(IpcSchemaGenerator::schemaFor(QStringLiteral("laptop"), &laptop), "functions",
                         QStringLiteral("setScale")),
                 json(R"([{"name": "setScale", "params": [{"name": "percent", "type": "integer"}]}])"));
    }

    void schemaCarriesTheTables()
    {
        RouterFixture fixture;
        Output output;
        const QString name = QStringLiteral("output");
        QVERIFY(fixture.valid());
        QVERIFY(fixture.router.registerTarget(name, &output));
        QVERIFY(fixture.router.start(fixture.sockPath));
        fixture.router.setFunctionInfo(name, functionTable());
        fixture.router.setEventInfo(name, eventTable());
        const QJsonObject schema = fixture.router.schemaFor(name);
        QCOMPARE(entries(schema, "functions", QStringLiteral("setScale")), json(R"([{
            "name": "setScale", "description": "Sets the scale of an output.",
            "lockClass": "refused", "timeoutMs": 700, "effect": "temporary",
            "params": [
                {"name": "output", "type": "string", "description": "The name of the output."},
                {"name": "scale", "type": "number", "description": "The scale.", "default": 1,
                 "minimum": 0.5, "maximum": 4, "unit": "x", "optional": true},
                {"name": "modes", "type": "array", "description": "The modes to keep.",
                 "items": {"type": "string", "enum": ["a", "b"]}, "optional": true}],
            "returns": {"type": "boolean", "description": "Whether the output changed."},
            "errors": [{"code": "NO_OUTPUT", "description": "The output is gone."}]}])"));
        // Both overloads have the entry of the name.
        const QJsonArray focus = entries(schema, "functions", QStringLiteral("focus"));
        QCOMPARE(focus.size(), 2);
        for (const QJsonValue& overload : focus) {
            QCOMPARE(overload.toObject().value(QLatin1String("description")).toString(),
                     QStringLiteral("Focuses an output."));
        }
        // The method returns nothing, and the table knows what it answers.
        QCOMPARE(entries(schema, "functions", QStringLiteral("windows")), json(R"([{
            "name": "windows", "description": "Lists the windows.", "lockClass": "reduced", "params": [],
            "returns": {"type": "array", "fields": [
                {"name": "id", "type": "string"},
                {"name": "title", "description": "The title.", "private": true}]}}])"));
        QVERIFY(entries(schema, "functions", QStringLiteral("nothing")).isEmpty());
        QCOMPARE(entries(schema, "signals", QStringLiteral("changed")), json(R"([{
            "name": "changed", "description": "An output changed.", "query": "windows", "params": [
                {"name": "output", "type": "string", "description": "Its name."},
                {"name": "isOn", "type": "boolean", "description": "Whether it is on.", "optional": true}]}])"));

        // A client gets the same.
        QString problem;
        const auto answer = roundtrip(fixture.sockPath,
                                      {{QStringLiteral("type"), QStringLiteral("schema")},
                                       {QStringLiteral("id"), 1},
                                       {QStringLiteral("target"), name}},
                                      &problem);
        QVERIFY2(answer, qPrintable(problem));
        QCOMPARE(answer->value(QLatin1String("result")).toObject(), schema);
    }

    void withoutDescriptionNamesTheGaps()
    {
        RouterFixture fixture;
        Output output;
        const QString name = QStringLiteral("output");
        QVERIFY(fixture.router.withoutDescription().isEmpty());
        QVERIFY(fixture.router.registerTarget(name, &output));
        QStringList all{
            QStringLiteral("output.changed"),          QStringLiteral("output.changed(isOn)"),
            QStringLiteral("output.changed(output)"),  QStringLiteral("output.focus"),
            QStringLiteral("output.focus(index)"),     QStringLiteral("output.open"),
            QStringLiteral("output.open(2)"),          QStringLiteral("output.open(link)"),
            QStringLiteral("output.setScale"),         QStringLiteral("output.setScale(modes)"),
            QStringLiteral("output.setScale(output)"), QStringLiteral("output.setScale(scale)"),
            QStringLiteral("output.windows"),
        };
        all.sort();
        QCOMPARE(fixture.router.withoutDescription(), all);
        fixture.router.setFunctionInfo(name, functionTable());
        fixture.router.setEventInfo(name, eventTable());
        QCOMPARE(fixture.router.withoutDescription(),
                 QStringList({QStringLiteral("output.focus(index)"), QStringLiteral("output.open"),
                              QStringLiteral("output.open(2)"), QStringLiteral("output.open(link)")}));
    }

    void eventTableFollowsTheRulesOfTheFunctionTable()
    {
        RouterFixture fixture;
        const QString name = QStringLiteral("output");
        auto first = std::make_unique<Output>();
        QVERIFY(fixture.router.registerTarget(name, first.get()));
        fixture.router.setEventInfo(name, eventTable(), first.get());
        const QList<IpcEventInfo> events = fixture.router.eventInfo(name);
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.first().arguments.size(), 2);
        first.reset();
        QVERIFY(fixture.router.eventInfo(name).isEmpty());

        fixture.router.setEventInfo(name, eventTable());
        Output second;
        QVERIFY(fixture.router.registerTarget(name, &second));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("setEventInfo: ignored the table")));
        fixture.router.setEventInfo(name, {{.name = QStringLiteral("other")}}, &second);
        QCOMPARE(fixture.router.eventInfo(name).first().name, QStringLiteral("changed"));
        fixture.router.setEventInfo(name, {});
        QVERIFY(fixture.router.eventInfo(name).isEmpty());
    }

    void overloadOfAPropertySignalNeedsADescription()
    {
        RouterFixture fixture;
        Level level;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("level"), &level));
        QCOMPARE(fixture.router.withoutDescription(),
                 QStringList({QStringLiteral("level.changed"), QStringLiteral("level.changed(reason)")}));
    }

    void qmlTablesUseTheNamesOfTheSchema()
    {
        RouterFixture fixture;
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        QQmlComponent component(&engine);
        component.setData(R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "radio"
    property string text: "Looks for stations."
    signal changed(string station)
    signal lost()
    function scan(band: string, count: int): var { return [] }
    functions: [{
        name: "scan", description: text, lockClass: "reduced", timeoutMs: 700, effect: "saved",
        params: [
            { name: "band", description: "The band.", enum: ["fm", "am"], default: "fm" },
            { name: "count", description: "How many.", minimum: 1, maximum: 9, unit: "stations" }
        ],
        returns: { description: "The stations.", type: "array",
                   fields: [{ name: "title", description: "Its title.", type: "string", private: true }] },
        errors: [{ code: "BUSY", description: "It scans." }]
    }]
    events: [{ name: "changed", description: "Another station plays.", query: "station",
               params: [{ name: "station", description: "Its name." }] }]
})",
                          QUrl());
        std::unique_ptr<QObject> radio(component.create());
        QVERIFY2(radio, qPrintable(component.errorString()));
        const QString name = QStringLiteral("radio");
        // Not textChanged, which QML made.
        QCOMPARE(fixture.router.withoutDescription(), QStringList{QStringLiteral("radio.lost")});
        const QJsonObject schema = fixture.router.schemaFor(name);
        QCOMPARE(entries(schema, "functions", QStringLiteral("scan")), json(R"([{
            "name": "scan", "description": "Looks for stations.", "lockClass": "reduced", "timeoutMs": 700,
            "effect": "saved", "params": [
                {"name": "band", "type": "string", "description": "The band.", "enum": ["fm", "am"], "default": "fm"},
                {"name": "count", "type": "integer", "description": "How many.", "minimum": 1, "maximum": 9,
                 "unit": "stations"}],
            "returns": {"type": "array", "description": "The stations.", "fields": [
                {"name": "title", "description": "Its title.", "type": "string", "private": true}]},
            "errors": [{"code": "BUSY", "description": "It scans."}]}])"));
        QCOMPARE(entries(schema, "signals", QStringLiteral("changed")), json(R"([{
            "name": "changed", "description": "Another station plays.", "query": "station",
            "params": [{"name": "station", "type": "string", "description": "Its name."}]}])"));

        // A binding in the table, and the end of the item.
        radio->setProperty("text", QStringLiteral("Scans."));
        QCOMPARE(fixture.router.functionInfo(name).first().description, QStringLiteral("Scans."));
        radio->setProperty("events", QVariantList());
        QVERIFY(fixture.router.eventInfo(name).isEmpty());
        radio.reset();
        QVERIFY(fixture.router.functionInfo(name).isEmpty());

        const QRegularExpression wrongType(
            QStringLiteral("'(enum|minimum)' of 'radio.keep\\(modes\\)' has the wrong type"));
        QTest::ignoreMessage(QtWarningMsg, wrongType);
        QTest::ignoreMessage(QtWarningMsg, wrongType);
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(QStringLiteral("'private' of 'radio.keep\\(title\\)' has the wrong")));
        QQmlComponent untyped(&engine);
        untyped.setData(R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "radio"
    property var fallback
    function keep(modes, count) { return 1 }
    function save(modes, on: bool): bool { return true }
    functions: [
        { name: "keep", timeoutMs: 10000 / 3,
          params: [{ name: "modes", enum: "fm", minimum: "1", default: fallback }],
          returns: { fields: [{ name: "title", private: 1 }, { name: "id", private: false }] } },
        { name: "save", returns: { type: "integer" },
          params: [{ name: "modes", type: "array", enum: ["fm", "am"] }, { name: "on", type: "string" }] }
    ]
})",
                        QUrl());
        radio.reset(untyped.create());
        QVERIFY2(radio, qPrintable(untyped.errorString()));
        const QJsonObject loose = fixture.router.schemaFor(name);
        QCOMPARE(entries(loose, "functions", QStringLiteral("keep")), json(R"([{
            "name": "keep", "timeoutMs": 3333, "params": [{"name": "modes"}, {"name": "count"}],
            "returns": {"fields": [{"name": "title", "private": true}, {"name": "id"}]}}])"));
        // The table adds a type that the declaration does not name, and
        // replaces none.
        QCOMPARE(entries(loose, "functions", QStringLiteral("save")), json(R"([{
            "name": "save", "returns": {"type": "boolean"}, "params": [
                {"name": "modes", "type": "array", "items": {"enum": ["fm", "am"]}},
                {"name": "on", "type": "boolean"}]}])"));
        radio.reset();

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("'forever' is not a value of effect")));
        QQmlComponent wrong(&engine);
        wrong.setData(R"(import PhosphorIpcTest 1.0
IpcTarget { target: "radio"; functions: [{ name: "scan", effect: "forever", lockClass: undefined }] })",
                      QUrl());
        radio.reset(wrong.create());
        QVERIFY2(radio, qPrintable(wrong.errorString()));
        QVERIFY(!fixture.router.functionInfo(name).first().effect);
        QVERIFY(!fixture.router.functionInfo(name).first().lockClass);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcTables)
#include "test_phosphor_ipc_tables.moc"
