// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// PhosphorIpcCli against a real router: the fixture program
// (phosphor_ipc_cli_fixture.cpp) runs as a child process, and the router
// of this process answers it. The test waits with the event loop running,
// so that the router can answer.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QByteArray>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QVariant>

#include <functional>
#include <vector>

using namespace PhosphorIpc;
using PhosphorIpcTests::RouterFixture;

namespace {

class Greeter : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE QString greet(const QString& name)
    {
        return QStringLiteral("hello %1").arg(name);
    }
};

// Its functions answer with what they got, as JSON.
class Tool : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    int runs = 0;
    std::vector<IpcPendingReply> replies;

    Q_INVOKABLE QJsonArray workspace(const QString& name)
    {
        return got({name});
    }
    Q_INVOKABLE QJsonArray volume(int delta)
    {
        return got({delta});
    }
    Q_INVOKABLE QJsonArray scale(const QString& output, double factor = 1.5, bool save = false)
    {
        return got({output, factor, save});
    }
    Q_INVOKABLE QJsonArray band(const QString& name, int count)
    {
        return got({name, count});
    }
    Q_INVOKABLE QJsonArray set(const QJsonObject& values, const QStringList& names)
    {
        return got({values, QJsonArray::fromStringList(names)});
    }
    Q_INVOKABLE QJsonArray any(const QVariant& value)
    {
        return got({QJsonValue::fromVariant(value)});
    }
    // Two overloads.
    Q_INVOKABLE QJsonArray focus(int index)
    {
        return got({index});
    }
    Q_INVOKABLE QJsonArray focus(const QString& output, int index)
    {
        return got({output, index});
    }
    // Two overloads with the same number of arguments.
    Q_INVOKABLE QJsonArray remove(int index)
    {
        return got({index});
    }
    Q_INVOKABLE QJsonArray remove(const QString& name)
    {
        return got({name});
    }
    // Sends an event to the caller, and answers.
    IpcRouter* router = nullptr;
    Q_INVOKABLE int progress()
    {
        return router->sendEvent(connectionId(), QStringLiteral("tool"), QStringLiteral("moved"), {text()}) ? 1 : 0;
    }
    Q_INVOKABLE QString exact(qint64 number)
    {
        return QString::number(number);
    }
    Q_INVOKABLE double precise()
    {
        return 1234567.5;
    }
    Q_INVOKABLE qint64 whole()
    {
        return 9007199254740993;
    }
    Q_INVOKABLE quint64 huge()
    {
        return 18446744073709551615U;
    }
    Q_INVOKABLE bool isOn()
    {
        return false;
    }
    Q_INVOKABLE QString text()
    {
        return QStringLiteral("a\u009b2Jb\u007f");
    }
    Q_INVOKABLE QJsonObject object()
    {
        return {{QStringLiteral("k"), text()}};
    }
    Q_INVOKABLE void broken()
    {
        sendErrorReply(QStringLiteral("BUSY"), text(), object());
    }
    Q_INVOKABLE void later()
    {
        replies.push_back(deferReply());
    }

Q_SIGNALS:
    void moved(const QString& text);

private:
    QJsonArray got(const QJsonArray& values)
    {
        ++runs;
        return values;
    }
};

// Answers a schema request, and does `onCall` for a call.
class FakeServer : public QObject
{
    Q_OBJECT
public:
    bool answersSchema = true;
    bool closesAfterSchema = false;
    std::function<void(QLocalSocket*)> onCall;
    int calls = 0;

    bool listen(const QString& path)
    {
        connect(&m_server, &QLocalServer::newConnection, this, [this] {
            QLocalSocket* const socket = m_server.nextPendingConnection();
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                while (socket->canReadLine()) {
                    answer(socket, QJsonDocument::fromJson(socket->readLine()).object());
                }
            });
        });
        return m_server.listen(path);
    }

private:
    void answer(QLocalSocket* socket, const QJsonObject& request)
    {
        if (request.value(QLatin1String("type")).toString() == QLatin1String("call")) {
            ++calls;
            onCall(socket);
        } else if (answersSchema) {
            const QJsonObject function{{QStringLiteral("name"), QStringLiteral("play")},
                                       {QStringLiteral("params"), QJsonArray{}}};
            socket->write(writeLine(buildReply(qint64(request.value(QLatin1String("id")).toInteger()),
                                               QJsonObject{{QStringLiteral("functions"), QJsonArray{function}}})));
            if (closesAfterSchema) {
                socket->flush();
                socket->abort();
            }
        } else {
            socket->abort();
        }
    }

    QLocalServer m_server;
};

struct Result
{
    int exitCode = -1;
    QString out;
    QString err;
};

// Runs the fixture with `args`, with IPC_CLI_TEST_SOCKET set to `socket`
// (unset when empty) and XDG_RUNTIME_DIR set to `runtime`.
Result runCli(const QStringList& args, const QString& socket, const QString& runtime)
{
    QProcess process;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("IPC_CLI_TEST_SOCKET"));
    if (!socket.isEmpty()) {
        env.insert(QStringLiteral("IPC_CLI_TEST_SOCKET"), socket);
    }
    env.insert(QStringLiteral("XDG_RUNTIME_DIR"), runtime);
    process.setProcessEnvironment(env);
    QSignalSpy finished(&process, &QProcess::finished);
    process.start(QStringLiteral(PHOSPHOR_IPC_CLI_FIXTURE), args);
    if (!process.waitForStarted(5000) || !finished.wait(10000)) {
        process.kill();
        process.waitForFinished();
        return {};
    }
    return {process.exitCode(), QString::fromUtf8(process.readAllStandardOutput()),
            QString::fromUtf8(process.readAllStandardError())};
}

// The words of a test, split at the spaces.
QStringList words(const char* line)
{
    return QString::fromUtf8(line).split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

} // namespace

class TestPhosphorIpcCli : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void callAndList_reachTheAppSocket()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Greeter greeter;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("greeter"), &greeter));
        QVERIFY(fixture.router.start(fixture.sockPath));

        const Result call = runCli({QStringLiteral("call"), QStringLiteral("greeter.greet"), QStringLiteral("--arg"),
                                    QStringLiteral("name=ipc")},
                                   fixture.sockPath, fixture.dir.path());
        QCOMPARE(call.exitCode, 0);
        QVERIFY2(call.out.contains(QStringLiteral("hello ipc")), qPrintable(call.out + call.err));

        const Result list = runCli({QStringLiteral("list")}, fixture.sockPath, fixture.dir.path());
        QCOMPARE(list.exitCode, 0);
        QCOMPARE(list.out.trimmed(), QStringLiteral("greeter"));
    }

    void defaultSocket_isInTheRuntimeDirectory()
    {
        // Without the variable, the program finds <app>.sock there.
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Greeter greeter;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("greeter"), &greeter));
        QVERIFY(fixture.router.start(QDir(fixture.dir.path()).filePath(QStringLiteral("ipc-cli-test.sock"))));

        const Result list = runCli({QStringLiteral("list")}, QString(), fixture.dir.path());
        QCOMPARE(list.exitCode, 0);
        QCOMPARE(list.out.trimmed(), QStringLiteral("greeter"));
    }

    void socketOption_overridesTheApp()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Greeter greeter;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("greeter"), &greeter));
        QVERIFY(fixture.router.start(fixture.sockPath));

        const QString elsewhere = QDir(fixture.dir.path()).filePath(QStringLiteral("none.sock"));
        // After the subcommand, too.
        const Result list = runCli({QStringLiteral("list"), QStringLiteral("--socket"), fixture.sockPath}, elsewhere,
                                   fixture.dir.path());
        QCOMPARE(list.exitCode, 0);
        QCOMPARE(list.out.trimmed(), QStringLiteral("greeter"));
    }

    void errors_haveTheirExitCodes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString none = QDir(dir.path()).filePath(QStringLiteral("none.sock"));

        const Result noServer = runCli({QStringLiteral("list")}, none, dir.path());
        QCOMPARE(noServer.exitCode, 3);
        QVERIFY2(noServer.err.startsWith(QStringLiteral("ipc-cli-test-ctl list: ")), qPrintable(noServer.err));

        const Result usage = runCli({}, none, dir.path());
        QCOMPARE(usage.exitCode, 2);
        QVERIFY(usage.err.startsWith(QStringLiteral("usage: ipc-cli-test-ctl [--socket PATH]")));
        QVERIFY(usage.err.contains(QStringLiteral("Controls the test router.")));
        QVERIFY(usage.err.contains(QStringLiteral("$IPC_CLI_TEST_SOCKET")));

        const Result version = runCli({QStringLiteral("--version")}, none, dir.path());
        QCOMPARE(version.exitCode, 0);
        QCOMPARE(version.out.trimmed(), QStringLiteral("ipc-cli-test-ctl 1.2.3"));

        const Result unknown = runCli({QStringLiteral("frobnicate")}, none, dir.path());
        QCOMPARE(unknown.exitCode, 2);
        QVERIFY(unknown.err.startsWith(QStringLiteral("ipc-cli-test-ctl: unknown subcommand 'frobnicate'")));
    }

    void runCommand_worksInAnAppThatParsesItsOwnLine()
    {
        // As a program with its own command line uses it: in this process, with its own
        // QCoreApplication. The client waits in a local event loop, in which
        // the router of this process answers.
        QVERIFY(PhosphorIpcCli::isCommand(QStringLiteral("call")));
        QVERIFY(PhosphorIpcCli::isCommand(QStringLiteral("subscribe")));
        QVERIFY(!PhosphorIpcCli::isCommand(QStringLiteral("ls")));

        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Greeter greeter;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("greeter"), &greeter));
        QVERIFY(fixture.router.start(fixture.sockPath));

        QCOMPARE(PhosphorIpcCli::runCommand(
                     QStringLiteral("host ctl"), QStringLiteral("call"),
                     {QStringLiteral("greeter.greet"), QStringLiteral("--arg"), QStringLiteral("name=x")},
                     fixture.sockPath),
                 0);
        // --socket in the words overrides the path that the program found.
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("list"),
                                            {QStringLiteral("--socket"), fixture.sockPath},
                                            QDir(fixture.dir.path()).filePath(QStringLiteral("none.sock"))),
                 0);
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("list"), {},
                                            QDir(fixture.dir.path()).filePath(QStringLiteral("none.sock"))),
                 3);
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("ls"), {}, fixture.sockPath), 2);
        // The host switches one off.
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("list"), {}, fixture.sockPath,
                                            {QStringLiteral("list")}),
                 2);
        // The short form.
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("greeter"),
                                            {QStringLiteral("greet"), QStringLiteral("x")}, fixture.sockPath),
                 0);
    }

    void argumentsFollowTheSchema_data()
    {
        QTest::addColumn<QStringList>("args");
        QTest::addColumn<QByteArray>("got");
        QTest::addColumn<QString>("problem");
        const auto good = [](const char* line, const char* got) {
            QTest::newRow(line) << words(line) << QByteArray(got) << QString();
        };
        const auto bad = [](const char* line, const char* problem) {
            QTest::newRow(line) << words(line) << QByteArray() << QString::fromUtf8(problem);
        };
        good("call tool.workspace --arg name=3", R"(["3"])");
        good("call tool.workspace 3", R"(["3"])");
        good("tool workspace 3", R"(["3"])");
        good("tool volume -5", "[-5]");
        good("tool volume -a delta=-5", "[-5]");
        good("tool workspace -- -x", R"(["-x"])");
        good("tool workspace -- --socket", R"(["--socket"])");
        good("tool workspace -", R"(["-"])");
        // By name in any order. The last optional ones stay away.
        good("tool band --arg count=2 --arg name=fm", R"(["fm",2])");
        good("tool band fm --arg=count=2", R"(["fm",2])");
        good("tool scale DP-1", R"(["DP-1",1.5,false])");
        good("tool scale DP-1 2", R"(["DP-1",2,false])");
        // The table gives a default for the one between.
        good("tool scale DP-1 --arg save=true", R"(["DP-1",3,true])");
        good("tool set {\"a\":1} [\"b\"]", R"([{"a":1},["b"]])");
        good("tool any 3", "[3]");
        good("tool any abc", R"(["abc"])");
        good("tool any --string value=3", R"(["3"])");
        good("tool scale DP-1 .5", R"(["DP-1",0.5,false])");
        good("tool volume +5", "[5]");
        // A number is a double, so it can be larger.
        good("tool scale DP-1 9223372036854775808", R"(["DP-1",9223372036854776000,false])");
        good("tool any --string value=9223372036854775808", R"(["9223372036854775808"])");
        good("tool remove 3", "[3]");
        good("tool focus 3", "[3]");
        good("tool focus DP-1 3", R"(["DP-1",3])");
        // A target with dots.
        good("call tool.sub.volume 1", "[1]");

        bad("tool band fm", "tool.band: argument 'count' is missing");
        bad("tool band fm --arg cuont=1", "no argument 'cuont', expects name, count");
        bad("tool band fm --arg name=am", "argument 'name' is given twice");
        bad("tool band --arg count=1 --arg count=2", "argument 'count' is given twice");
        bad("tool volume 1 2", "too many values, expects at most 1 (delta)");
        bad("tool isOn 1", "takes no arguments");
        bad("tool volume 1.5", "argument 'delta' must be a whole number, got '1.5'");
        bad("tool exact 9223372036854775808", "'number' must be a whole number from -2^63 to 2^63 - 1");
        bad("tool any -9223372036854775809", "'value' must be a whole number from -2^63 to 2^63 - 1");
        bad("tool exact -9223372036854775809", "'number' must be a whole number from -2^63 to 2^63 - 1");
        bad("tool exact 1e19", "'number' must be a whole number, with only digits from 2^53 on");
        bad("tool exact 9007199254740993.0", "'number' must be a whole number, with only digits from 2^53 on");
        bad("tool volume abc", "must be a whole number, got 'abc'");
        bad("tool scale DP-1 x", "must be a number, got 'x'");
        bad("tool scale DP-1 1 yes", "must be true or false, got 'yes'");
        bad("tool set [] []", "must be a JSON object, got '[]'");
        bad("tool set {} {}", "must be a JSON array, got '{}'");
        bad("tool focus", "(index): argument 'index' is missing; (output, index): argument 'output' is missing");
        // The router would call the first form with it.
        bad("tool remove --arg name=3", "the server calls another form with this number of arguments");
        bad("tool remove abc", "must be a whole number, got 'abc'");
        bad("tool volume --delta 5", "unknown option '--delta'");
        bad("tool volume --arg", "--arg requires NAME=VALUE");
        bad("tool volume --string 5", "--string expects NAME=VALUE, got '5'");
        bad("tool volume 5 --timeout -1", "--timeout expects seconds");
        bad("call tool", "must be in the form");
        bad("call --timeout=0.5 tool.isOn", "must be in the form");
        bad("subscribe --count=0.5", "must be in the form");
    }

    void argumentsFollowTheSchema()
    {
        QFETCH(QStringList, args);
        QFETCH(QByteArray, got);
        QFETCH(QString, problem);
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Tool tool;
        Tool dotted;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("tool"), &tool));
        QVERIFY(fixture.router.registerTarget(QStringLiteral("tool.sub"), &dotted));
        fixture.router.setFunctionInfo(
            QStringLiteral("tool"),
            {{.name = QStringLiteral("scale"), .arguments = {{.name = QStringLiteral("factor"), .defaultValue = 3}}}});
        QVERIFY(fixture.router.start(fixture.sockPath));

        const Result result = runCli(args, fixture.sockPath, fixture.dir.path());
        if (problem.isEmpty()) {
            QVERIFY2(result.exitCode == 0, qPrintable(result.err));
            QCOMPARE(QJsonDocument::fromJson(result.out.toUtf8()).toJson(QJsonDocument::Compact), got);
        } else {
            QCOMPARE(result.exitCode, 2);
            QVERIFY2(result.err.contains(problem), qPrintable(result.err));
            QCOMPARE(tool.runs + dotted.runs, 0);
        }
    }

    void resultsAndErrors()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Tool tool;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("tool"), &tool));
        QVERIFY(fixture.router.start(fixture.sockPath));
        const auto run = [&fixture](const char* line) {
            return runCli(words(line), fixture.sockPath, fixture.dir.path());
        };
        // A false is a state, and no error.
        const Result isOn = run("tool isOn");
        QCOMPARE(isOn.exitCode, 0);
        QCOMPARE(isOn.out, QStringLiteral("false\n"));
        QCOMPARE(run("tool precise").out, QStringLiteral("1234567.5\n"));
        QCOMPARE(run("tool exact 9007199254740993").out, QStringLiteral("9007199254740993\n"));
        QCOMPARE(run("tool exact +9007199254740993").out, QStringLiteral("9007199254740993\n"));

        // The router and the program keep each digit that fits in a qint64.
        QCOMPARE(run("tool whole").out, QStringLiteral("9007199254740993\n"));
        QCOMPARE(run("tool huge").out, QStringLiteral("18446744073709552000\n"));
        QCOMPARE(run("tool exact -9223372036854775808").out, QStringLiteral("-9223372036854775808\n"));

        // No text of the server reaches the terminal with a control character.
        QCOMPARE(run("tool text").out, QStringLiteral("a\\x9b2Jb\\x7f\n"));
        const Result object = run("tool object");
        QVERIFY2(object.out.contains(QStringLiteral("a\\u009b2Jb\\u007f")), qPrintable(object.out));
        QCOMPARE(QJsonDocument::fromJson(object.out.toUtf8()).object(), tool.object());
        const Result broken = run("tool broken");
        QCOMPARE(broken.exitCode, 1);
        QCOMPARE(broken.err,
                 QStringLiteral("ipc-cli-test-ctl call: BUSY: a\\x9b2Jb\\x7f (detail: "
                                "{\"k\":\"a\\u009b2Jb\\u007f\"})\n"));

        QCOMPARE(run("none run").exitCode, 1);
        QVERIFY(run("none run").err.contains(QStringLiteral("NO_SUCH_TARGET")));
        QCOMPARE(run("tool none").exitCode, 1);
        QVERIFY(run("tool none").err.contains(QStringLiteral("NO_SUCH_FN")));

        // Names that no target has, and a target without a function.
        QCOMPARE(run("completion tool").exitCode, 2);
        QCOMPARE(run("tool").exitCode, 2);
        QCOMPARE(run("list --all").exitCode, 2);
        QCOMPARE(run("list tool").exitCode, 2);
    }

    void eachCommandFiltersTheTextOfTheServer()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Tool tool;
        tool.router = &fixture.router;
        // Also a target with dots and a control character in its name.
        const QString name = QStringLiteral("a.b\u009b");
        QVERIFY(fixture.router.registerTarget(QStringLiteral("tool"), &tool));
        QVERIFY(fixture.router.registerTarget(name, &tool));
        fixture.router.setFunctionInfo(name, {{.name = QStringLiteral("isOn"), .description = tool.text()}});
        QVERIFY(fixture.router.start(fixture.sockPath));
        const auto run = [&fixture](const QStringList& args) {
            return runCli(args, fixture.sockPath, fixture.dir.path());
        };
        const QString escaped = QStringLiteral("a\\u009b2Jb\\u007f");
        QCOMPARE(run({QStringLiteral("list")}).out, QStringLiteral("a.b\\x9b\ntool\n"));
        const Result schema = run({QStringLiteral("schema"), name});
        QCOMPARE(schema.exitCode, 0);
        QVERIFY2(schema.out.contains(escaped), qPrintable(schema.out));
        QVERIFY(!schema.out.contains(QChar(0x9b)));
        const Result progress = run(words("tool progress"));
        QCOMPARE(progress.out, QStringLiteral("1\n"));
        QVERIFY2(progress.err.contains(escaped), qPrintable(progress.err));

        // The event ends the program with its connection.
        QTimer events;
        connect(&events, &QTimer::timeout, &tool, [&] {
            if (fixture.router.hasSubscribers(name, QStringLiteral("moved"))) {
                fixture.router.broadcastEvent(name, QStringLiteral("moved"), {tool.text()});
                events.stop();
                QTimer::singleShot(100, &tool, [&fixture] {
                    fixture.router.stop();
                });
            }
        });
        events.start(10);
        const Result subscribe = run({QStringLiteral("subscribe"), name + QStringLiteral(".moved")});
        QCOMPARE(subscribe.exitCode, 1);
        QVERIFY2(subscribe.out.contains(escaped), qPrintable(subscribe.out + subscribe.err));
    }

    void namesOfSubcommands()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Tool tool;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("list"), &tool));
        QVERIFY(fixture.router.start(fixture.sockPath));
        // The subcommand wins, and takes no arguments.
        QCOMPARE(runCli(words("list isOn"), fixture.sockPath, fixture.dir.path()).exitCode, 2);
        QCOMPARE(runCli(words("call list.isOn"), fixture.sockPath, fixture.dir.path()).exitCode, 0);
        for (const char* const reserved : {"batch", "help", "completion"}) {
            QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QString::fromLatin1(reserved),
                                                {QStringLiteral("isOn")}, fixture.sockPath),
                     2);
        }

        // A program that switches two of them off.
        qputenv("IPC_CLI_TEST_DISABLED", "list,subscribe");
        const auto reset = qScopeGuard([] {
            qunsetenv("IPC_CLI_TEST_DISABLED");
        });
        const Result off = runCli(words("list"), fixture.sockPath, fixture.dir.path());
        QCOMPARE(off.exitCode, 2);
        QVERIFY2(off.err.contains(QStringLiteral("unknown subcommand 'list'")), qPrintable(off.err));
        QVERIFY(off.err.contains(QStringLiteral("  schema <target>")));
        QVERIFY(!off.err.contains(QStringLiteral("  subscribe <target>")));
        QCOMPARE(runCli(words("call list.isOn"), fixture.sockPath, fixture.dir.path()).exitCode, 0);
    }

    void timeLimits()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Tool tool;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("tool"), &tool));
        fixture.router.setFunctionInfo(QStringLiteral("tool"), {{.name = QStringLiteral("later"), .timeoutMs = 123}});
        QVERIFY(fixture.router.start(fixture.sockPath));
        // The table, and then --timeout in its place.
        const Result table = runCli(words("tool later"), fixture.sockPath, fixture.dir.path());
        QCOMPARE(table.exitCode, 4);
        QVERIFY2(table.err.contains(QStringLiteral("(123ms)")), qPrintable(table.err));
        const Result given = runCli(words("tool later --timeout 0.5"), fixture.sockPath, fixture.dir.path());
        QCOMPARE(given.exitCode, 4);
        // Without a limit, the answer can take longer than each of them.
        QTimer::singleShot(2500, &tool, [&tool] {
            tool.replies.back().finish(7);
        });
        const Result late = runCli(words("tool later --timeout 0"), fixture.sockPath, fixture.dir.path());
        QCOMPARE(late.exitCode, 0);
        QCOMPARE(late.out, QStringLiteral("7\n"));
        QVERIFY2(!given.err.contains(QStringLiteral("(123ms)")), qPrintable(given.err));
    }

    void lostConnection()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        FakeServer server;
        QVERIFY(server.listen(path));
        // After the call went out, it can have run.
        server.onCall = [](QLocalSocket* socket) {
            socket->abort();
        };
        QCOMPARE(runCli(words("player play"), path, dir.path()).exitCode, 1);
        QCOMPARE(server.calls, 1);
        // The server goes away between the two requests. Without a limit, the
        // program must still end.
        server.closesAfterSchema = true;
        const int code = runCli(words("player play --timeout 0"), path, dir.path()).exitCode;
        QVERIFY2(code == 1 || code == 3, qPrintable(QString::number(code)));
        QCOMPARE(server.calls, 1);
        // Before that, it did not.
        server.answersSchema = false;
        QCOMPARE(runCli(words("player play"), path, dir.path()).exitCode, 3);
        QCOMPARE(server.calls, 1);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcCli)
#include "test_phosphor_ipc_cli.moc"
