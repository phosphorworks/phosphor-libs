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
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QVariant>

#include <csignal>
#include <functional>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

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

// A target with a state and events.
class Theme : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    QString mode = QStringLiteral("dark");
    int calls = 0;

    Q_INVOKABLE QJsonObject status()
    {
        return {{QStringLiteral("mode"), mode},
                {QStringLiteral("accent"), QJsonArray{1, QJsonObject{{QStringLiteral("name"), QStringLiteral("x")}}}}};
    }
    Q_INVOKABLE QString echo(const QString& text)
    {
        ++calls;
        return text;
    }
    Q_INVOKABLE void nothing()
    {
        ++calls;
    }
    Q_INVOKABLE void fails()
    {
        ++calls;
        sendErrorReply(QStringLiteral("BUSY"), QStringLiteral("not now"));
    }

Q_SIGNALS:
    void modeChanged(const QString& mode);
    void accentChanged(int accent);
};

// A target with a query that works and two that do not.
class TwoStates : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    IpcRouter* router = nullptr;
    int goodCalls = 0;
    int badCalls = 0;
    int slowMs = 0;

    Q_INVOKABLE int good()
    {
        return ++goodCalls;
    }
    // Also sends an event to its caller only.
    Q_INVOKABLE int noisy()
    {
        router->sendEvent(connectionId(), QStringLiteral("states"), QStringLiteral("goodChanged"), {99});
        return ++goodCalls;
    }
    // Holds the event loop of the router.
    Q_INVOKABLE int slow()
    {
        QThread::msleep(slowMs);
        return ++goodCalls;
    }
    Q_INVOKABLE void broken()
    {
        ++badCalls;
        sendErrorReply(QStringLiteral("BUSY"), QStringLiteral("not now"));
    }
    Q_INVOKABLE void later()
    {
        ++badCalls;
        m_replies.push_back(deferReply());
    }

Q_SIGNALS:
    void goodChanged(int value);
    void badChanged();

private:
    std::vector<IpcPendingReply> m_replies;
};

// Runs `action` one time, as soon as `condition` is true.
void when(QObject* context, std::function<bool()> condition, std::function<void()> action)
{
    auto* const timer = new QTimer(context);
    QObject::connect(timer, &QTimer::timeout, context,
                     [timer, condition = std::move(condition), action = std::move(action)] {
                         if (condition()) {
                             timer->stop();
                             timer->deleteLater();
                             action();
                         }
                     });
    timer->start(10);
}

// Answers a schema request, and does `onCall` for a call.
class FakeServer : public QObject
{
    Q_OBJECT
public:
    bool answersSchema = true;
    bool closesAfterSchema = false;
    std::function<void(QLocalSocket*)> onCall;
    // The events in the schema.
    QJsonArray events;
    int connections = 0;
    // Runs in place of the answer to a schema request, and gets it.
    std::function<void(QLocalSocket*, const std::function<void()>&)> onSchema;
    int calls = 0;

    bool listen(const QString& path)
    {
        connect(&m_server, &QLocalServer::newConnection, this, [this] {
            QLocalSocket* const socket = m_server.nextPendingConnection();
            ++connections;
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                while (socket->canReadLine()) {
                    answer(socket, QJsonDocument::fromJson(socket->readLine()).object());
                }
            });
        });
        return m_server.listen(path);
    }
    void close()
    {
        m_server.close();
    }

private:
    void answer(QLocalSocket* socket, const QJsonObject& request)
    {
        if (request.value(QLatin1String("type")).toString() == QLatin1String("call")) {
            ++calls;
            onCall(socket);
        } else if (onSchema) {
            onSchema(socket, [this, socket, request] {
                answerSchema(socket, request);
            });
        } else if (answersSchema) {
            answerSchema(socket, request);
        } else {
            socket->abort();
        }
    }

    void answerSchema(QLocalSocket* socket, const QJsonObject& request)
    {
        const QJsonObject function{{QStringLiteral("name"), QStringLiteral("play")},
                                   {QStringLiteral("params"), QJsonArray{}}};
        socket->write(writeLine(buildReply(
            qint64(request.value(QLatin1String("id")).toInteger()),
            QJsonObject{{QStringLiteral("functions"), QJsonArray{function}}, {QStringLiteral("signals"), events}})));
        if (closesAfterSchema) {
            socket->flush();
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
// (unset when empty) and XDG_RUNTIME_DIR set to `runtime`. `onStart` gets the
// process, whose input is empty without it.
Result runCli(const QStringList& args, const QString& socket, const QString& runtime,
              const std::function<void(QProcess&)>& onStart = &QProcess::closeWriteChannel)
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
    if (!process.waitForStarted(5000)) {
        return {};
    }
    onStart(process);
    if (process.state() != QProcess::NotRunning && !finished.wait(10000)) {
        process.kill();
        process.waitForFinished();
        return {};
    }
    return {process.exitCode(), QString::fromUtf8(process.readAllStandardOutput()),
            QString::fromUtf8(process.readAllStandardError())};
}

// The same with `input` on stdin.
Result runCliWith(const QByteArray& input, const QStringList& args, const RouterFixture& fixture)
{
    return runCli(args, fixture.sockPath, fixture.dir.path(), [&input](QProcess& process) {
        process.write(input);
        process.closeWriteChannel();
    });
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
        bad("subscribe --count=0.5", "--count expects a whole number from 1, got '0.5'");
        bad("subscribe --count 0 tool.moved", "--count expects a whole number from 1, got '0'");
        bad("subscribe tool.moved --timeout -1", "--timeout expects seconds");
        bad("subscribe tool.moved --nope", "unknown option '--nope'");
        bad("subscribe tool", "must be in the form <target>.<event>, got 'tool'");
        bad("subscribe --initial", "expects one or more <target>.<event>");
        bad("tool volume 1 --field", "'--field' requires a path argument");
        bad("--field a..b tool volume 1", "got 'a..b'");
        bad("list --field 0", "names, which have no --field");
        bad("batch tool", "takes only --keep-going, got 'tool'");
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
        for (const char* const reserved : {"help", "completion"}) {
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
        QVERIFY(!off.err.contains(QStringLiteral("  --reconnect")));
        QVERIFY(off.err.contains(QStringLiteral("  batch [--keep-going]")));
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

    // Such as "$N" of a script where N is not set.
    void emptyOptionValue()
    {
        const auto check = [](const QStringList& args) {
            const Result result = runCli(args, QStringLiteral("/nonexistent/a.sock"), QStringLiteral("/nonexistent"));
            QCOMPARE(result.exitCode, 2);
            QVERIFY2(result.err.contains(QStringLiteral("' requires a ")), qPrintable(result.err));
        };
        check({QStringLiteral("subscribe"), QStringLiteral("a.b"), QStringLiteral("--count"), QString()});
        check({QStringLiteral("list"), QStringLiteral("--socket"), QString()});
        check({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("--field"), QString()});
    }

    void output_data()
    {
        QTest::addColumn<QStringList>("args");
        QTest::addColumn<int>("exitCode");
        QTest::addColumn<QString>("out");
        QTest::addColumn<QString>("problem");
        const auto row = [](const char* line, int exitCode, const char* out, const char* problem = "") {
            QTest::newRow(line) << words(line) << exitCode << QString::fromUtf8(out) << QString::fromUtf8(problem);
        };
        row("theme status --compact", 0, "{\"accent\":[1,{\"name\":\"x\"}],\"mode\":\"dark\"}\n");
        row("--compact theme status", 0, "{\"accent\":[1,{\"name\":\"x\"}],\"mode\":\"dark\"}\n");
        row("theme status --field mode", 0, "dark\n");
        row("call theme.status --field=accent.0", 0, "1\n");
        row("theme status --field accent.1.name", 0, "x\n");
        row("theme status --field accent.1 --compact", 0, "{\"name\":\"x\"}\n");
        row("theme status --field accent.2", 1, "", "ipc-cli-test-ctl call: the result has no field 'accent.2'\n");
        row("theme status --field accent.+1", 1, "", "ipc-cli-test-ctl call: the result has no field 'accent.+1'\n");
        row("theme status --field mode.x", 1, "", "ipc-cli-test-ctl call: the result has no field 'mode.x'\n");
        row("theme status --quiet", 0, "");
        row("theme status --quiet --field none", 1, "", "ipc-cli-test-ctl call: the result has no field 'none'\n");
        row("theme fails --quiet", 1, "", "ipc-cli-test-ctl call: BUSY: not now\n");
        row("theme echo -- --quiet", 0, "--quiet\n");
        row("schema theme --field target", 0, "theme\n");
        row("list --quiet", 0, "");
        row("list --compact", 0, "theme\n");
    }

    void output()
    {
        QFETCH(QStringList, args);
        RouterFixture fixture;
        Theme theme;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("theme"), &theme));
        QVERIFY(fixture.router.start(fixture.sockPath));
        const Result result = runCli(args, fixture.sockPath, fixture.dir.path());
        QTEST(result.exitCode, "exitCode");
        QTEST(result.out, "out");
        QTEST(result.err, "problem");
    }

    void subscribe_severalEvents()
    {
        RouterFixture fixture;
        Theme theme;
        Tool tool;
        IpcRouter& router = fixture.router;
        const QString themeName = QStringLiteral("theme");
        const QString mode = QStringLiteral("modeChanged");
        const QString accent = QStringLiteral("accentChanged");
        QVERIFY(router.registerTarget(themeName, &theme));
        QVERIFY(router.registerTarget(QStringLiteral("tool"), &tool));
        QVERIFY(router.start(fixture.sockPath));
        const auto run = [&](const char* line) {
            when(
                &theme,
                [&] {
                    return router.hasSubscribers(themeName, mode) && router.hasSubscribers(themeName, accent);
                },
                [&] {
                    router.broadcastEvent(themeName, accent, {3});
                    router.broadcastEvent(themeName, mode, {QStringLiteral("a\nb")});
                    router.broadcastEvent(themeName, accent, {4});
                });
            return runCli(words(line), fixture.sockPath, fixture.dir.path());
        };
        // An event that the line has two times comes one time.
        const Result two = run("subscribe theme.modeChanged theme.accentChanged theme.modeChanged --count 2");
        QCOMPARE(two.exitCode, 0);
        QCOMPARE(two.out,
                 QStringLiteral("{\"args\":[3],\"event\":\"accentChanged\",\"target\":\"theme\"}\n"
                                "{\"args\":[\"a\\nb\"],\"event\":\"modeChanged\",\"target\":\"theme\"}\n"));
        const Result every = run("subscribe theme.modeChanged theme.* tool.moved --count 3 --field event");
        QCOMPARE(every.exitCode, 0);
        QCOMPARE(every.out, QStringLiteral("accentChanged\nmodeChanged\naccentChanged\n"));
        // One event is one line.
        const Result text = run("subscribe theme.* --count 3 --field args.0");
        QCOMPARE(text.out, QStringLiteral("3\na\\x0ab\n4\n"));
        const Result quiet = run("subscribe theme.* --count 3 --quiet");
        QCOMPARE(quiet.exitCode, 0);
        QCOMPARE(quiet.out, QString());

        // The time.
        const Result few = run("subscribe theme.* --count 4 --timeout 1");
        QCOMPARE(few.exitCode, 4);
        QVERIFY2(few.err.contains(QStringLiteral("3 of 4 events came in time")), qPrintable(few.err));
        const Result all = run("subscribe theme.* --timeout 1 --field event");
        QCOMPARE(all.exitCode, 0);
        QCOMPARE(all.out.count(QLatin1Char('\n')), 3);
    }

    void subscribe_errors()
    {
        RouterFixture fixture;
        Theme theme;
        Greeter greeter;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("theme"), &theme));
        QVERIFY(fixture.router.registerTarget(QStringLiteral("greeter"), &greeter));
        QVERIFY(fixture.router.start(fixture.sockPath));
        const auto check = [&fixture](const char* line, int exitCode, const char* problem,
                                      const std::function<void(QProcess&)>& onStart) {
            const Result result = runCli(words(line), fixture.sockPath, fixture.dir.path(), onStart);
            QVERIFY2(result.err.contains(QString::fromUtf8(problem)), qPrintable(result.err));
            QCOMPARE(result.exitCode, exitCode);
        };
        check("subscribe theme.none", 1, "NO_SUCH_SIGNAL", &QProcess::closeWriteChannel);
        check("subscribe none.*", 1, "NO_SUCH_TARGET", &QProcess::closeWriteChannel);
        check("subscribe theme.none --initial", 1, "target 'theme' has no event 'none'", &QProcess::closeWriteChannel);
        check("subscribe greeter.*", 1, "target 'greeter' has no events", &QProcess::closeWriteChannel);
        check("subscribe theme.modeChanged --initial", 1, "the schema names no query for 'theme.modeChanged'",
              &QProcess::closeWriteChannel);
        const auto isSubscribed = [&fixture] {
            return fixture.router.hasSubscribers(QStringLiteral("theme"), QStringLiteral("modeChanged"));
        };
        // The normal end.
        check("subscribe theme.modeChanged", 0, "", [&](QProcess& process) {
            when(&process, isSubscribed, [&process] {
                process.terminate();
            });
        });
        QTRY_VERIFY(!isSubscribed());
        // Not with events that did not come.
        check("subscribe theme.modeChanged --count 2", 1, "interrupted after 0 of 2 events", [&](QProcess& process) {
            when(&process, isSubscribed, [&process] {
                process.terminate();
            });
        });
        QTRY_VERIFY(!isSubscribed());
        // One subscription ends, and the connection stays.
        when(&theme, isSubscribed, [&] {
            fixture.router.unregisterTarget(QStringLiteral("theme"), &theme);
        });
        check("subscribe theme.modeChanged", 1, "NO_SUCH_TARGET", &QProcess::closeWriteChannel);

        const QString none = QDir(fixture.dir.path()).filePath(QStringLiteral("none.sock"));
        QCOMPARE(runCli(words("subscribe theme.modeChanged"), none, fixture.dir.path()).exitCode, 3);
        QCOMPARE(runCli(words("subscribe a.b --reconnect --timeout 0.5"), none, fixture.dir.path()).exitCode, 4);
        // A server that answers nothing.
        QLocalServer silent;
        QVERIFY(silent.listen(none));
        const Result hung = runCli(words("subscribe a.b c.d"), none, fixture.dir.path());
        QCOMPARE(hung.err.count(QLatin1Char('\n')), 1);
        QCOMPARE(hung.exitCode, 4);
        QVERIFY2(hung.err.contains(QStringLiteral("timed out")), qPrintable(hung.err));
    }

    void subscribe_outputThatFails()
    {
        RouterFixture fixture;
        Theme theme;
        const QString name = QStringLiteral("theme");
        const QString mode = QStringLiteral("modeChanged");
        QVERIFY(fixture.router.registerTarget(name, &theme));
        QVERIFY(fixture.router.start(fixture.sockPath));
        // Whether one event ends the program. `output` is its stdout.
        const auto ends = [&](int output, QProcess& process) {
            process.setChildProcessModifier([output] {
                ::dup2(output, STDOUT_FILENO);
            });
            process.start(QStringLiteral(PHOSPHOR_IPC_CLI_FIXTURE),
                          {QStringLiteral("--socket"), fixture.sockPath, QStringLiteral("subscribe"),
                           QStringLiteral("theme.modeChanged")});
            const bool isSubscribed = QTest::qWaitFor([&] {
                return fixture.router.hasSubscribers(name, mode);
            });
            fixture.router.broadcastEvent(name, mode, {});
            return isSubscribed && QTest::qWaitFor([&process] {
                       return process.state() == QProcess::NotRunning;
                   });
        };
        const int full = ::open("/dev/full", O_WRONLY | O_CLOEXEC);
        if (full >= 0) {
            QProcess process;
            const bool ended = ends(full, process);
            ::close(full);
            QVERIFY(ended);
            QCOMPARE(process.exitStatus(), QProcess::NormalExit);
            QCOMPARE(process.exitCode(), 1);
        }
        QTRY_VERIFY(!fixture.router.hasSubscribers(name, mode));

        // A pipe whose reader is gone.
        int pipe[2] = {-1, -1};
        QVERIFY(::pipe(pipe) == 0);
        ::close(pipe[0]);
        QProcess process;
        const bool ended = ends(pipe[1], process);
        ::close(pipe[1]);
        QVERIFY(ended);
        QCOMPARE(process.exitCode(), process.exitStatus() == QProcess::NormalExit ? 1 : SIGPIPE);
    }

    void subscribe_initial()
    {
        RouterFixture fixture;
        Theme theme;
        IpcRouter& router = fixture.router;
        const QString name = QStringLiteral("theme");
        const QString mode = QStringLiteral("modeChanged");
        QVERIFY(router.registerTarget(name, &theme));
        router.setEventInfo(name, {{.name = mode, .query = QStringLiteral("status")}});
        QVERIFY(router.start(fixture.sockPath));
        // One event of the two has a query.
        when(
            &theme,
            [&] {
                return router.hasSubscribers(name, mode);
            },
            [&] {
                router.broadcastEvent(name, mode, {QStringLiteral("light")});
            });
        const Result result =
            runCli(words("subscribe theme.* --initial --count 1"), fixture.sockPath, fixture.dir.path());
        QCOMPARE(result.exitCode, 0);
        QCOMPARE(result.out,
                 QStringLiteral("{\"event\":\"modeChanged\",\"initial\":{\"accent\":[1,{\"name\":\"x\"}],"
                                "\"mode\":\"dark\"},\"target\":\"theme\"}\n"
                                "{\"args\":[\"light\"],\"event\":\"modeChanged\",\"target\":\"theme\"}\n"));
    }

    void subscribe_reconnect()
    {
        RouterFixture fixture;
        Theme theme;
        IpcRouter& router = fixture.router;
        const QString name = QStringLiteral("theme");
        const QString mode = QStringLiteral("modeChanged");
        const auto isSubscribed = [&] {
            return router.hasSubscribers(name, mode);
        };
        const auto addTarget = [&] {
            QVERIFY(router.registerTarget(name, &theme));
            router.setEventInfo(name, {{.name = mode, .query = QStringLiteral("status")}});
        };
        // The server comes, its target comes later, goes and comes again, and
        // then the server restarts.
        QTimer::singleShot(300, &theme, [&] {
            QVERIFY(router.start(fixture.sockPath));
        });
        QTimer::singleShot(900, &theme, addTarget);
        when(&theme, isSubscribed, [&] {
            router.unregisterTarget(name, &theme);
            theme.mode = QStringLiteral("light");
            addTarget();
            when(&theme, isSubscribed, [&] {
                router.stop();
                theme.mode = QStringLiteral("blue");
                QVERIFY(router.start(fixture.sockPath));
                when(&theme, isSubscribed, [&] {
                    router.broadcastEvent(name, mode, {QStringLiteral("red")});
                });
            });
        });
        const Result result = runCli(words("subscribe theme.modeChanged --initial --reconnect --count 1 --timeout 8"),
                                     fixture.sockPath, fixture.dir.path());
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QStringList modes;
        const QStringList lines = result.out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString& line : lines) {
            const QJsonObject event = QJsonDocument::fromJson(line.toUtf8()).object();
            modes.append(event.contains(QLatin1String("initial"))
                             ? event.value(QLatin1String("initial")).toObject().value(QLatin1String("mode")).toString()
                             : event.value(QLatin1String("args")).toArray().first().toString());
        }
        QCOMPARE(modes, words("dark light blue red"));
        // Each problem one time: no server, no target, no target again, and the
        // end of the connection.
        QVERIFY2(result.err.count(QLatin1Char('\n')) <= 5, qPrintable(result.err));
    }

    // The tries for an event whose query fails, or never answers, do not touch
    // the other events of the target.
    void subscribe_oneQueryFails_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("problem");
        QTest::newRow("error") << QStringLiteral("broken") << QStringLiteral("BUSY");
        QTest::newRow("no answer") << QStringLiteral("later") << QStringLiteral("no answer to the query");
    }

    void subscribe_oneQueryFails()
    {
        QFETCH(QString, query);
        QFETCH(QString, problem);
        RouterFixture fixture;
        TwoStates states;
        IpcRouter& router = fixture.router;
        const QString name = QStringLiteral("states");
        const QString good = QStringLiteral("goodChanged");
        QVERIFY(router.registerTarget(name, &states));
        router.setEventInfo(
            name,
            {{.name = good, .query = QStringLiteral("good")}, {.name = QStringLiteral("badChanged"), .query = query}});
        QVERIFY(router.start(fixture.sockPath));
        // Three tries of the bad query, and an event at each step.
        int events = 0;
        bool wasLost = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &states, [&] {
            // Before the first subscription, and after the last event.
            if (events == 3 || (events == 0 && !router.hasSubscribers(name, good))) {
                return;
            }
            wasLost = wasLost || !router.hasSubscribers(name, good);
            if (states.badCalls > events) {
                router.broadcastEvent(name, good, {++events});
            }
        });
        timer.start(5);
        const Result result = runCli(words("subscribe states.* --initial --reconnect --count 3 --timeout 9"),
                                     fixture.sockPath, fixture.dir.path());
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QVERIFY(!wasLost);
        QCOMPARE(states.goodCalls, 1);
        QVERIFY(states.badCalls >= 3);
        QCOMPARE(result.out,
                 QStringLiteral("{\"event\":\"goodChanged\",\"initial\":1,\"target\":\"states\"}\n"
                                "{\"args\":[1],\"event\":\"goodChanged\",\"target\":\"states\"}\n"
                                "{\"args\":[2],\"event\":\"goodChanged\",\"target\":\"states\"}\n"
                                "{\"args\":[3],\"event\":\"goodChanged\",\"target\":\"states\"}\n"));
        // One time, not at each try.
        QCOMPARE(result.err.count(problem), 1);
        QCOMPARE(result.err.count(QLatin1Char('\n')), 1);
    }

    // The requests after a query that holds the server wait for it. That is no
    // server that hangs.
    void subscribe_queryHoldsServer_data()
    {
        QTest::addColumn<QString>("args");
        QTest::addColumn<int>("slowMs");
        QTest::addColumn<int>("timeoutMs");
        QTest::addColumn<QString>("badQuery");
        const QString once = QStringLiteral("subscribe states.* --initial --count 1");
        QTest::newRow("one query") << once << 2500 << 8000 << QString();
        // The tries for the other target wait too.
        QTest::newRow("--reconnect") << QStringLiteral("subscribe states.* none.x --initial --reconnect --count 1")
                                     << 2500 << 8000 << QString();
        // Each one is in its time, and the second answer comes after it.
        QTest::newRow("two queries") << once << 1100 << 0 << QStringLiteral("slow");
    }

    void subscribe_queryHoldsServer()
    {
        QFETCH(QString, args);
        QFETCH(int, slowMs);
        QFETCH(int, timeoutMs);
        QFETCH(QString, badQuery);
        RouterFixture fixture;
        TwoStates states;
        states.slowMs = slowMs;
        const int calls = badQuery.isEmpty() ? 1 : 2;
        IpcRouter& router = fixture.router;
        const QString name = QStringLiteral("states");
        const QString bad = QStringLiteral("badChanged");
        QVERIFY(router.registerTarget(name, &states));
        router.setFunctionInfo(name, {{.name = QStringLiteral("slow"), .timeoutMs = timeoutMs}});
        router.setEventInfo(name,
                            {{.name = QStringLiteral("goodChanged"), .query = QStringLiteral("slow")},
                             {.name = bad, .query = badQuery}});
        QVERIFY(router.start(fixture.sockPath));
        when(
            &states,
            [&] {
                return states.goodCalls == calls && router.hasSubscribers(name, bad);
            },
            [&] {
                router.broadcastEvent(name, bad, {});
            });
        const Result result = runCli(args.split(QLatin1Char(' ')), fixture.sockPath, fixture.dir.path());
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QCOMPARE(states.goodCalls, calls);
        QCOMPARE(result.out.count(QLatin1String("initial")), states.goodCalls);
        QVERIFY2(result.out.endsWith(QStringLiteral("{\"args\":[],\"event\":\"badChanged\",\"target\":\"states\"}\n")),
                 qPrintable(result.out));
    }

    // The event that a query sends to its caller is not one of a subscription,
    // also while another subscription waits for its turn.
    void subscribe_queryThatSendsAnEvent()
    {
        RouterFixture fixture;
        TwoStates states;
        IpcRouter& router = fixture.router;
        states.router = &router;
        const QString name = QStringLiteral("states");
        const QString bad = QStringLiteral("badChanged");
        QVERIFY(router.registerTarget(name, &states));
        router.setEventInfo(name,
                            {{.name = QStringLiteral("goodChanged"), .query = QStringLiteral("noisy")},
                             {.name = bad, .query = QStringLiteral("noisy")}});
        QVERIFY(router.start(fixture.sockPath));
        when(
            &states,
            [&] {
                return states.goodCalls == 2;
            },
            [&] {
                router.broadcastEvent(name, bad, {});
            });
        const Result result =
            runCli(words("subscribe states.* --initial --count 1"), fixture.sockPath, fixture.dir.path());
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QCOMPARE(states.goodCalls, 2);
        QVERIFY2(!result.out.contains(QLatin1String("99")), qPrintable(result.out));
        QVERIFY2(result.out.endsWith(QStringLiteral("{\"args\":[],\"event\":\"badChanged\",\"target\":\"states\"}\n")),
                 qPrintable(result.out));
    }

    // Two queries that never answer do not keep back a later event.
    void subscribe_eachEventGetsItsTurn()
    {
        RouterFixture fixture;
        TwoStates a;
        TwoStates b;
        TwoStates c;
        IpcRouter& router = fixture.router;
        QVERIFY(router.registerTarget(QStringLiteral("a"), &a));
        QVERIFY(router.registerTarget(QStringLiteral("b"), &b));
        QVERIFY(router.registerTarget(QStringLiteral("c"), &c));
        const QString bad = QStringLiteral("badChanged");
        const QString good = QStringLiteral("goodChanged");
        router.setEventInfo(QStringLiteral("a"), {{.name = bad, .query = QStringLiteral("later")}});
        router.setEventInfo(QStringLiteral("b"), {{.name = bad, .query = QStringLiteral("later")}});
        router.setEventInfo(QStringLiteral("c"), {{.name = good, .query = QStringLiteral("good")}});
        QVERIFY(router.start(fixture.sockPath));
        when(
            &c,
            [&] {
                return router.hasSubscribers(QStringLiteral("c"), good);
            },
            [&] {
                router.broadcastEvent(QStringLiteral("c"), good, {5});
            });
        const Result result =
            runCli(words("subscribe a.badChanged b.badChanged c.goodChanged --initial --reconnect --count 1 "
                         "--timeout 9"),
                   fixture.sockPath, fixture.dir.path());
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QCOMPARE(c.goodCalls, 1);
    }

    // The number of queries that wait does not matter for the time until the
    // program leaves a server that hangs.
    void subscribe_leavesServerThatHangs()
    {
        RouterFixture fixture;
        FakeServer server;
        for (int i = 0; i < 10; ++i) {
            server.events.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("event%1").arg(i)},
                                             {QStringLiteral("query"), QStringLiteral("play")}});
        }
        QVERIFY(server.listen(fixture.sockPath));
        // One schema, and then nothing.
        bool hangs = false;
        server.onSchema = [&hangs](QLocalSocket* /*socket*/, const std::function<void()>& answer) {
            if (!hangs) {
                hangs = true;
                answer();
            }
        };
        const Result result =
            runCli(words("subscribe a.* --initial --reconnect --timeout 8"), fixture.sockPath, fixture.dir.path());
        QCOMPARE(result.exitCode, 4);
        QVERIFY2(server.connections >= 2, qPrintable(result.err));
        QCOMPARE(result.err.count(QStringLiteral("timed out waiting for response")), 1);
        QCOMPARE(result.err.count(QStringLiteral("no answer to the query of")), 1);
    }

    // A result that a full disk does not take is not a success.
    void results_outputThatFails_data()
    {
        QTest::addColumn<QString>("args");
        QTest::addColumn<QByteArray>("input");
        QTest::addColumn<int>("calls");
        QTest::newRow("call") << QStringLiteral("theme echo a") << QByteArray() << 1;
        QTest::newRow("batch") << QStringLiteral("batch") << QByteArray("theme echo a\ntheme echo b\n") << 1;
        QTest::newRow("batch --keep-going")
            << QStringLiteral("batch --keep-going") << QByteArray("theme echo a\ntheme echo b\n") << 2;
        QTest::newRow("list") << QStringLiteral("list") << QByteArray() << 0;
        QTest::newRow("schema") << QStringLiteral("schema theme") << QByteArray() << 0;
    }

    void results_outputThatFails()
    {
        QFETCH(QString, args);
        QFETCH(QByteArray, input);
        QFETCH(int, calls);
        if (!QFileInfo::exists(QStringLiteral("/dev/full"))) {
            QSKIP("no /dev/full");
        }
        RouterFixture fixture;
        Theme theme;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("theme"), &theme));
        QVERIFY(fixture.router.start(fixture.sockPath));
        QProcess process;
        process.setStandardOutputFile(QStringLiteral("/dev/full"));
        QSignalSpy finished(&process, &QProcess::finished);
        process.start(QStringLiteral(PHOSPHOR_IPC_CLI_FIXTURE),
                      QStringList{QStringLiteral("--socket"), fixture.sockPath}
                          + args.split(QLatin1Char(' '), Qt::SkipEmptyParts));
        QVERIFY(process.waitForStarted(5000));
        process.write(input);
        process.closeWriteChannel();
        QVERIFY(process.state() == QProcess::NotRunning || finished.wait(10000));
        const QString err = QString::fromUtf8(process.readAllStandardError());
        QVERIFY2(err.contains(QStringLiteral("cannot write the output")), qPrintable(err));
        QCOMPARE(process.exitCode(), 1);
        QCOMPARE(theme.calls, calls);
    }

    // The tries for a target that is missing do not end a query that takes its
    // time.
    void subscribe_slowQuery()
    {
        RouterFixture fixture;
        Tool tool;
        IpcRouter& router = fixture.router;
        const QString name = QStringLiteral("tool");
        const QString moved = QStringLiteral("moved");
        QVERIFY(router.registerTarget(name, &tool));
        router.setFunctionInfo(name, {{.name = QStringLiteral("later"), .timeoutMs = 8000}});
        router.setEventInfo(name, {{.name = moved, .query = QStringLiteral("later")}});
        QVERIFY(router.start(fixture.sockPath));
        when(
            &tool,
            [&tool] {
                return !tool.replies.empty();
            },
            [&] {
                QTimer::singleShot(3500, &tool, [&] {
                    tool.replies.front().finish(7);
                    router.broadcastEvent(name, moved, {8});
                });
            });
        const Result result = runCli(words("subscribe tool.moved none.x --initial --reconnect --count 1 --timeout 8"),
                                     fixture.sockPath, fixture.dir.path());
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QCOMPARE(tool.replies.size(), 1);
        QCOMPARE(result.out,
                 QStringLiteral("{\"event\":\"moved\",\"initial\":7,\"target\":\"tool\"}\n"
                                "{\"args\":[8],\"event\":\"moved\",\"target\":\"tool\"}\n"));
    }

    void batch_data()
    {
        QTest::addColumn<QString>("args");
        QTest::addColumn<QByteArray>("input");
        QTest::addColumn<int>("exitCode");
        QTest::addColumn<QString>("out");
        QTest::addColumn<QString>("problem");
        QTest::addColumn<int>("calls");
        const QString plain = QStringLiteral("batch");
        const QString keep = QStringLiteral("batch --keep-going");
        QTest::newRow("quotes") << plain
                                << QByteArray(
                                       "# A comment\n\n  theme echo 'a \"b\\ c'\r\n"
                                       "call theme.echo \"a \\\"b\\\\ \\c\" --quiet\n"
                                       "theme echo a\\ b\\'c\ntheme echo ''\ntheme echo x\"y z\"'w'")
                                << 0 << QStringLiteral("a \"b\\ c\na b'c\n\nxy zw\n") << QString() << 5;
        QTest::newRow("output") << QStringLiteral("batch --compact")
                                << QByteArray("theme status\ntheme status --field mode\ntheme nothing\n") << 0
                                << QStringLiteral("{\"accent\":[1,{\"name\":\"x\"}],\"mode\":\"dark\"}\ndark\n")
                                << QString() << 1;
        QTest::newRow("stops") << plain << QByteArray("theme echo 1\ntheme fails\ntheme echo 2\n") << 1
                               << QStringLiteral("1\n")
                               << QStringLiteral("ipc-cli-test-ctl batch: line 2: BUSY: not now\n") << 2;
        QTest::newRow("goes on") << keep << QByteArray("theme echo\ntheme fails\ntheme echo 2\n") << 2
                                 << QStringLiteral("2\n")
                                 << QStringLiteral(
                                        "ipc-cli-test-ctl batch: line 1: theme.echo: argument 'text' is missing\n"
                                        "ipc-cli-test-ctl batch: line 2: BUSY: not now\n")
                                 << 2;
        const auto wrong = [&plain](const char* line, const char* problem) {
            QTest::newRow(line)
                << plain << QByteArray(line) << 2 << QString()
                << QStringLiteral("ipc-cli-test-ctl batch: line 1: %1\n").arg(QString::fromUtf8(problem)) << 0;
        };
        wrong("theme echo 'a", "a ' has no end");
        wrong("theme", "expects TARGET FUNCTION [VALUE...]");
        wrong("list theme", "expects TARGET FUNCTION [VALUE...]");
        wrong("call theme", "call expects <target>.<fn>");
        wrong("theme echo x --field a..b", "--field expects names and indexes with dots between them, got 'a..b'");
        QTest::newRow("space at the end")
            << plain << QByteArray("theme echo a\\ \n") << 0 << QStringLiteral("a \n") << QString() << 1;
        QTest::newRow("empty") << plain << QByteArray() << 0 << QString() << QString() << 0;
    }

    void batch()
    {
        QFETCH(QString, args);
        QFETCH(QByteArray, input);
        RouterFixture fixture;
        Theme theme;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("theme"), &theme));
        QVERIFY(fixture.router.start(fixture.sockPath));
        const Result result = runCliWith(input, args.split(QLatin1Char(' ')), fixture);
        QTEST(result.err, "problem");
        QTEST(result.out, "out");
        QTEST(result.exitCode, "exitCode");
        QTEST(theme.calls, "calls");
    }

    void batch_runsEachLineWhenItComes()
    {
        RouterFixture fixture;
        Theme theme;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("theme"), &theme));
        QVERIFY(fixture.router.start(fixture.sockPath));
        const Result result =
            runCli({QStringLiteral("batch")}, fixture.sockPath, fixture.dir.path(), [&theme](QProcess& process) {
                process.write("theme echo a\n");
                QTRY_COMPARE(process.bytesAvailable(), 2);
                QCOMPARE(theme.calls, 1);
                process.write("theme echo b\n");
                process.closeWriteChannel();
            });
        QCOMPARE(result.exitCode, 0);
        QCOMPARE(result.out, QStringLiteral("a\nb\n"));
    }

    // The late answer to one call is not the answer to the next one.
    void batch_lateAnswer()
    {
        RouterFixture fixture;
        Tool tool;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("tool"), &tool));
        QVERIFY(fixture.router.start(fixture.sockPath));
        fixture.router.setFunctionInfo(QStringLiteral("tool"), {{.name = QStringLiteral("later"), .timeoutMs = 300}});
        when(
            &tool,
            [&tool] {
                return tool.replies.size() == 2;
            },
            [&tool] {
                tool.replies.front().finish(1);
                tool.replies.back().finish(2);
            });
        const Result result = runCliWith("tool later\ntool later --timeout 5\n",
                                         {QStringLiteral("batch"), QStringLiteral("--keep-going")}, fixture);
        QCOMPARE(result.exitCode, 4);
        QCOMPARE(result.out, QStringLiteral("2\n"));
    }

    // The server comes after the first line, and restarts between two others.
    void batch_connectsAgain()
    {
        RouterFixture fixture;
        Theme theme;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("theme"), &theme));
        const Result result = runCli({QStringLiteral("batch"), QStringLiteral("--keep-going")}, fixture.sockPath,
                                     fixture.dir.path(), [&fixture](QProcess& process) {
                                         process.write("theme echo a\n");
                                         process.setReadChannel(QProcess::StandardError);
                                         QTRY_VERIFY(process.bytesAvailable() > 0);
                                         process.setReadChannel(QProcess::StandardOutput);
                                         QVERIFY(fixture.router.start(fixture.sockPath));
                                         process.write("theme echo b\n");
                                         QTRY_COMPARE(process.bytesAvailable(), 2);
                                         fixture.router.stop();
                                         QVERIFY(fixture.router.start(fixture.sockPath));
                                         process.write("theme echo c\n");
                                         process.closeWriteChannel();
                                     });
        QCOMPARE(result.out, QStringLiteral("b\nc\n"));
        // Not 3, because calls went out after the first line.
        QCOMPARE(result.exitCode, 1);
        QCOMPARE(result.err.count(QLatin1Char('\n')), 1);
    }

    // A --timeout is for all requests of a line together.
    void batch_oneTimeLimit()
    {
        RouterFixture fixture;
        FakeServer server;
        QVERIFY(server.listen(fixture.sockPath));
        int schemas = 0;
        // The first connection ends late, and the second one gets no answer.
        server.onSchema = [&schemas](QLocalSocket* socket, const std::function<void()>& answer) {
            ++schemas;
            if (schemas == 1) {
                answer();
            } else if (schemas == 2) {
                QTimer::singleShot(900, socket, &QLocalSocket::abort);
            }
        };
        server.onCall = [](QLocalSocket* socket) {
            socket->write(writeLine(buildReply(2, QJsonValue())));
        };
        const Result result = runCliWith("player play\nplayer play --timeout 3\n", {QStringLiteral("batch")}, fixture);
        // The second connection got the rest of the time.
        static const QRegularExpression message(
            QStringLiteral("line 2: timed out waiting for response \\(([0-9]+)ms\\)"));
        const QRegularExpressionMatch match = message.match(result.err);
        QVERIFY2(match.hasMatch(), qPrintable(result.err));
        QVERIFY2(match.captured(1).toInt() <= 2100, qPrintable(result.err));
        QCOMPARE(schemas, 3);
        QCOMPARE(server.calls, 1);
        QCOMPARE(result.exitCode, 4);
    }

    void batch_connection()
    {
        RouterFixture fixture;
        // No server, and no call went out.
        const QStringList keepGoing{QStringLiteral("batch"), QStringLiteral("--keep-going")};
        QCOMPARE(runCliWith("player play\nplayer play\n", keepGoing, fixture).exitCode, 3);

        // The server goes away after the first call.
        FakeServer server;
        QVERIFY(server.listen(fixture.sockPath));
        server.onCall = [&server](QLocalSocket* socket) {
            socket->write(writeLine(buildReply(2, QJsonValue())));
            socket->flush();
            socket->abort();
            server.close();
        };
        const Result result = runCliWith("player play\nplayer play\n", keepGoing, fixture);
        QCOMPARE(server.calls, 1);
        QCOMPARE(result.exitCode, 1);
        QVERIFY2(result.err.startsWith(QStringLiteral("ipc-cli-test-ctl batch: line 2: ")), qPrintable(result.err));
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
