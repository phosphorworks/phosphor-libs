// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// `list --all`, `help` and `completion` of PhosphorIpcCli. The fixture program
// runs as a child process against the router of this process. The last tests
// load the script of each shell that is installed and press Tab.

#include "ipcclitesthelpers.h"
#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <vector>

#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace PhosphorIpc;
using PhosphorIpcTests::Result;
using PhosphorIpcTests::RouterFixture;
using PhosphorIpcTests::runCli;

namespace {

class Theme : public QObject
{
    Q_OBJECT
public:
    QStringList modes;
    QStringList runs;

    Q_INVOKABLE void setMode(const QString& mode, bool save = false)
    {
        modes.append(mode);
        runs.append(QStringLiteral("setMode %1 %2").arg(mode).arg(save));
    }
    Q_INVOKABLE QJsonObject status()
    {
        runs.append(QStringLiteral("status"));
        return {};
    }
    Q_INVOKABLE void setSizes(const QStringList& names, double size)
    {
        runs.append(QStringLiteral("setSizes %1 %2").arg(names.size()).arg(size));
    }
    // Two overloads, without a description.
    Q_INVOKABLE int focus(int index)
    {
        return index;
    }
    Q_INVOKABLE int focus(const QString& output, int index)
    {
        return output.isEmpty() ? 0 : index;
    }

Q_SIGNALS:
    void modeChanged(const QString& mode);
    void reset();
};

class Plain : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE void run()
    {
    }
};

// A router with two targets, and with a table for one of them.
class HelpFixture : public RouterFixture
{
public:
    Theme theme;
    Plain plain;

    bool start()
    {
        if (!valid() || !router.registerTarget(QStringLiteral("theme"), &theme)
            || !router.registerTarget(QStringLiteral("dotted.name"), &plain)) {
            return false;
        }
        router.setFunctionInfo(
            QStringLiteral("theme"),
            {{.name = QStringLiteral("setMode"),
              .lockClass = IpcLockClass::Refused,
              .timeoutMs = 1500,
              .description = QStringLiteral("Sets the mode."),
              .arguments = {{.name = QStringLiteral("mode"),
                             .description = QStringLiteral("The new mode."),
                             .allowedValues = {QStringLiteral("dark"), QStringLiteral("light"),
                                               QStringLiteral("high contrast")}},
                            {.name = QStringLiteral("save"), .description = QStringLiteral("Whether it stays.")}},
              .errors = {{.code = QStringLiteral("BUSY"), .description = QStringLiteral("A change runs.")}},
              .effect = IpcEffect::Temporary},
             {.name = QStringLiteral("status"),
              .lockClass = IpcLockClass::Reduced,
              .description = QStringLiteral("Tells the mode."),
              .result =
                  {.description = QStringLiteral("The state."),
                   .fields = {{.name = QStringLiteral("mode"),
                               .description = QStringLiteral("The mode."),
                               .type = QStringLiteral("string")},
                              {.name = QStringLiteral("title"), .type = QStringLiteral("string"), .isPrivate = true}}}},
             {.name = QStringLiteral("setSizes"),
              .description = QStringLiteral("Sets \u009b2J sizes."),
              .arguments = {{.name = QStringLiteral("names"),
                             .allowedValues = {QStringLiteral("bar"), QStringLiteral("dock")}},
                            {.name = QStringLiteral("size"),
                             .defaultValue = 2,
                             .minimum = 0.5,
                             .maximum = 4,
                             .unit = QStringLiteral("px")}}}},
            &theme);
        router.setEventInfo(QStringLiteral("theme"),
                            {{.name = QStringLiteral("modeChanged"),
                              .description = QStringLiteral("The mode changed."),
                              .query = QStringLiteral("status")}},
                            &theme);
        return router.start(sockPath);
    }

    Result run(const QStringList& args)
    {
        return runCli(args, sockPath, dir.path());
    }
};

QStringList words(const QString& line)
{
    return line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

// What the program answers to the script of a shell, as "kind value" lines.
QStringList candidates(HelpFixture& fixture, const char* shell, const QStringList& line)
{
    const Result result = fixture.run(QStringList{QStringLiteral("completion"), QStringLiteral("--candidates"),
                                                  QString::fromLatin1(shell), QStringLiteral("--")}
                                      + line);
    QStringList found;
    if (result.exitCode != 0) {
        return {QStringLiteral("exit %1: %2").arg(result.exitCode).arg(result.err)};
    }
    const QStringList lines = result.out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& text : lines) {
        found.append(text.section(QLatin1Char('\t'), 0, 1).replace(QLatin1Char('\t'), QLatin1Char(' ')));
    }
    return found;
}

// An interactive shell on a pseudo terminal, with a directory that has the
// program under its name first in $PATH.
class Shell
{
public:
    Shell() = default;
    Q_DISABLE_COPY_MOVE(Shell)
    ~Shell()
    {
        if (m_pid > 0) {
            ::kill(m_pid, SIGKILL);
            ::waitpid(m_pid, nullptr, 0);
        }
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }

    bool start(const QStringList& command, const HelpFixture& fixture)
    {
        const QString bin = fixture.dir.filePath(QStringLiteral("bin"));
        if (!QDir().mkpath(bin)
            || !QFile::link(QStringLiteral(PHOSPHOR_IPC_CLI_FIXTURE), bin + QStringLiteral("/ipc-cli-test-ctl"))) {
            return false;
        }
        // All of it before the fork.
        std::vector<QByteArray> arguments;
        for (const QString& word : command) {
            arguments.push_back(QFile::encodeName(word));
        }
        std::vector<char*> argv;
        for (QByteArray& word : arguments) {
            argv.push_back(word.data());
        }
        argv.push_back(nullptr);
        const QByteArray path = QFile::encodeName(bin) + ':' + qgetenv("PATH");
        const QByteArray socket = QFile::encodeName(fixture.sockPath);
        const QByteArray home = QFile::encodeName(fixture.dir.path());
        winsize size{};
        size.ws_row = 50;
        size.ws_col = 200;
        m_pid = ::forkpty(&m_fd, nullptr, nullptr, &size);
        if (m_pid == 0) {
            ::setenv("PATH", path.constData(), 1);
            ::setenv("IPC_CLI_TEST_SOCKET", socket.constData(), 1);
            ::setenv("HOME", home.constData(), 1);
            ::setenv("ZDOTDIR", home.constData(), 1);
            ::setenv("TERM", "dumb", 1);
            ::unsetenv("INPUTRC");
            ::execvp(argv.front(), argv.data());
            ::_exit(127);
        }
        return m_pid > 0 && ::fcntl(m_fd, F_SETFL, O_NONBLOCK) == 0;
    }

    void type(const QByteArray& text)
    {
        m_seen.clear();
        QCOMPARE(::write(m_fd, text.constData(), std::size_t(text.size())), ssize_t(text.size()));
    }

    // Waits for the text after the last type(), with the router running.
    bool shows(const QByteArray& text)
    {
        return QTest::qWaitFor(
            [this, &text] {
                char buffer[4096];
                for (ssize_t n = 0; (n = ::read(m_fd, buffer, sizeof buffer)) > 0;) {
                    m_seen.append(buffer, n);
                }
                return m_seen.contains(text);
            },
            15000);
    }
    [[nodiscard]] QByteArray seen() const
    {
        return m_seen;
    }

private:
    pid_t m_pid = -1;
    int m_fd = -1;
    QByteArray m_seen;
};

} // namespace

class TestPhosphorIpcCliHelp : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void listAll_printsEachFunctionWithItsArguments()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const Result all = fixture.run(words(QStringLiteral("list --all")));
        QCOMPARE(all.exitCode, 0);
        QCOMPARE(all.out,
                 QStringLiteral("dotted.name.run\n"
                                "theme.setMode <mode> [save]\n"
                                "theme.status\n"
                                "theme.setSizes <names> [size]\n"
                                "theme.focus <index>\n"
                                "theme.focus <output> <index>\n"));
        QCOMPARE(fixture.run({QStringLiteral("list")}).out, QStringLiteral("dotted.name\ntheme\n"));
        QCOMPARE(fixture.run(words(QStringLiteral("list --all --quiet"))).out, QString());
        QCOMPARE(fixture.run(words(QStringLiteral("list --every"))).exitCode, 2);
        QCOMPARE(fixture.run(words(QStringLiteral("list --all --field x"))).exitCode, 2);
        QCOMPARE(fixture.theme.runs, QStringList());
    }

    void help_describesATarget()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const QString expected = QStringLiteral(
            "theme\n"
            "\n"
            "Functions:\n"
            "  setMode <mode> [save]\n"
            "      Sets the mode.\n"
            "  status\n"
            "      Tells the mode.\n"
            "  setSizes <names> [size]\n"
            "      Sets \\x9b2J sizes.\n"
            "  focus <index>\n"
            "  focus <output> <index>\n"
            "\n"
            "Events:\n"
            "  modeChanged <mode>\n"
            "      The mode changed.\n"
            "  reset\n");
        for (const char* const line : {"help theme", "theme --help", "theme -h"}) {
            const Result help = fixture.run(words(QString::fromLatin1(line)));
            QCOMPARE(help.out, expected);
            QCOMPARE(help.exitCode, 0);
        }
        QCOMPARE(fixture.run(words(QStringLiteral("help dotted.name"))).out,
                 QStringLiteral("dotted.name\n\nFunctions:\n  run\n"));
    }

    void help_describesAFunction()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const QString expected = QStringLiteral(
            "theme.setMode <mode> [save]\n"
            "  Sets the mode.\n"
            "\n"
            "Arguments:\n"
            "  mode: string; one of: dark, light, high contrast\n"
            "      The new mode.\n"
            "  save: boolean; optional\n"
            "      Whether it stays.\n"
            "\n"
            "Errors:\n"
            "  BUSY\n"
            "      A change runs.\n"
            "\n"
            "The value is temporary.\n"
            "While the session is locked, the call fails.\n"
            "The answer can take 1.5 seconds.\n");
        for (const char* const line : {"help theme.setMode", "call theme.setMode --help", "theme setMode --help",
                                       "theme setMode dark --help", "call theme.setMode --arg mode=x -h"}) {
            const Result help = fixture.run(words(QString::fromLatin1(line)));
            QCOMPARE(help.out, expected);
            QCOMPARE(help.exitCode, 0);
        }
        // None of them ran.
        QCOMPARE(fixture.theme.runs, QStringList());
        // A value that looks like the option.
        QCOMPARE(fixture.run(words(QStringLiteral("theme setMode -- --help"))).exitCode, 0);
        QCOMPARE(fixture.theme.modes, QStringList{QStringLiteral("--help")});

        QCOMPARE(fixture.run(words(QStringLiteral("help theme.status"))).out,
                 QStringLiteral("theme.status\n"
                                "  Tells the mode.\n"
                                "\n"
                                "Result: object\n"
                                "  The state.\n"
                                "  mode: string\n"
                                "      The mode.\n"
                                "  title: string; not in a reduced answer\n"
                                "\n"
                                "While the session is locked, the function does less.\n"));
        QCOMPARE(fixture.run(words(QStringLiteral("help theme.setSizes"))).out,
                 QStringLiteral("theme.setSizes <names> [size]\n"
                                "  Sets \\x9b2J sizes.\n"
                                "\n"
                                "Arguments:\n"
                                "  names: array of string; each one of: bar, dock\n"
                                "  size: number in px; from 0.5 to 4; default 2\n"));
        // Each overload, with an empty line between them.
        QCOMPARE(fixture.run(words(QStringLiteral("help theme.focus"))).out,
                 QStringLiteral("theme.focus <index>\n"
                                "\n"
                                "Arguments:\n"
                                "  index: integer\n"
                                "\n"
                                "Result: integer\n"
                                "\n"
                                "theme.focus <output> <index>\n"
                                "\n"
                                "Arguments:\n"
                                "  output: string\n"
                                "  index: integer\n"
                                "\n"
                                "Result: integer\n"));
        QCOMPARE(fixture.run(words(QStringLiteral("help dotted.name.run"))).out, QStringLiteral("dotted.name.run\n"));
    }

    void help_describesAnEvent()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        QCOMPARE(fixture.run(words(QStringLiteral("help theme.modeChanged"))).out,
                 QStringLiteral("theme.modeChanged <mode>\n"
                                "  The mode changed.\n"
                                "\n"
                                "Arguments:\n"
                                "  mode: string\n"
                                "\n"
                                "An event. 'ipc-cli-test-ctl subscribe theme.modeChanged' prints it.\n"
                                "With --initial, the state comes from theme.status.\n"));
    }

    void help_errors()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const auto fails = [&fixture](const char* line, int code, const char* message) {
            const Result result = fixture.run(words(QString::fromLatin1(line)));
            QVERIFY2(result.err.contains(QString::fromLatin1(message)), qPrintable(result.err));
            QCOMPARE(result.exitCode, code);
            QCOMPARE(result.out, QString());
        };
        fails("help nothing", 1, "NO_SUCH_TARGET");
        fails("help nothing.at.all", 1, "NO_SUCH_TARGET: no target 'nothing.at.all' or 'nothing.at'");
        fails("help theme.nothing", 1, "NO_SUCH_FN: target 'theme' has no function or event 'nothing'");
        fails("call theme.nothing --help", 1, "NO_SUCH_FN");
        fails("help theme setMode", 2, "expects <target> or <target>.<name>");
        fails("help theme --field x", 2, "no --field");

        const QString none = fixture.dir.filePath(QStringLiteral("none.sock"));
        QCOMPARE(runCli(words(QStringLiteral("help theme")), none, fixture.dir.path()).exitCode, 3);
        QCOMPARE(runCli(words(QStringLiteral("list --all")), none, fixture.dir.path()).exitCode, 3);

        // The usage text needs no server.
        for (const char* const line : {"help", "--help", "list --help", "subscribe -h", "call --help",
                                       "list --all --help", "subscribe theme.reset --count 1 --help",
                                       "batch --keep-going -h", "schema theme --help", "help theme --help"}) {
            const Result usage = runCli(words(QString::fromLatin1(line)), none, fixture.dir.path());
            QCOMPARE(usage.exitCode, 0);
            QVERIFY2(usage.out.startsWith(QStringLiteral("usage: ipc-cli-test-ctl ")), qPrintable(usage.out));
            QVERIFY(usage.out.contains(QStringLiteral("  completion bash|zsh|fish")));
        }
    }

    void usageText()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const auto usage = [&fixture] {
            return runCli({QStringLiteral("--help")}, fixture.sockPath, fixture.dir.path()).out;
        };
        const QString all = usage();
        for (const char* const part :
             {"\nControls the test router.\n\nTARGET FUNCTION invokes a function on a target",
              "\nSubcommands:\n  call <target>.<fn> [VALUE...] [options]\n      The same as TARGET FUNCTION.\n  list ",
              "\n  schema <target>\n      ", "\n  batch [--keep-going]\n      ", "\n  help [<target>[.<name>]]\n      ",
              "\nOptions of a call:\n  --arg NAME=VALUE, -a NAME=VALUE  Give an argument by its name.\n",
              "\n  --help, -h                       Describe the function. It does not run.\n",
              "\nOptions of subscribe:\n  --count N          End after N events.\n",
              "\nOptions of the output:\n  --compact     Print JSON on one line.\n",
              "\nOther options:\n  --socket PATH, -s PATH  Talk to the socket at PATH.\n",
              "\nExit codes:\n  0  Success, also when a function returns false.\n  1  ", "\n  4  No answer in time."}) {
            QVERIFY2(all.contains(QLatin1String(part)),
                     qPrintable(QLatin1String(part) + QStringLiteral("\n--\n") + all));
        }
        const QStringList lines = all.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            QVERIFY2(line.size() <= 80 && !line.endsWith(QLatin1Char(' ')), qPrintable(line));
        }

        qputenv("IPC_CLI_TEST_DISABLED", "help,subscribe");
        const auto reset = qScopeGuard([] {
            qunsetenv("IPC_CLI_TEST_DISABLED");
        });
        // "--help" as the first word stays.
        const QString some = usage();
        QVERIFY(some.contains(QStringLiteral("\n  batch [--keep-going]\n")));
        QVERIFY2(!some.contains(QStringLiteral("subscribe")), qPrintable(some));
        QVERIFY2(!some.contains(QStringLiteral("--help")), qPrintable(some));
        QVERIFY2(!some.contains(QStringLiteral("  help ")), qPrintable(some));
    }

    // "a.b.c" can be the function b.c of the target a.
    void functionsWithDotsInTheirNames()
    {
        RouterFixture place; // only for its folder
        QVERIFY(place.valid());
        QStringList calls;
        QLocalServer server;
        connect(&server, &QLocalServer::newConnection, this, [&server, &calls] {
            QLocalSocket* const socket = server.nextPendingConnection();
            connect(socket, &QLocalSocket::readyRead, socket, [socket, &calls] {
                while (socket->canReadLine()) {
                    const QJsonObject request = QJsonDocument::fromJson(socket->readLine()).object();
                    const qint64 id = request.value(QLatin1String("id")).toInteger();
                    const QString type = request.value(QLatin1String("type")).toString();
                    const QString target = request.value(QLatin1String("target")).toString();
                    const auto function = [](const char* name) {
                        return QJsonObject{{QStringLiteral("name"), QString::fromLatin1(name)},
                                           {QStringLiteral("params"),
                                            QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("n")},
                                                                   {QStringLiteral("type"), QStringLiteral("integer")},
                                                                   {QStringLiteral("enum"), QJsonArray{-1, -2, 3}}}}}};
                    };
                    if (type == QLatin1String("list")) {
                        socket->write(writeLine(buildReply(
                            id, QJsonArray{QStringLiteral("a"), QStringLiteral("a.b"), QStringLiteral("--quiet")})));
                    } else if (type == QLatin1String("call")) {
                        calls.append(target + QLatin1Char('/') + request.value(QLatin1String("fn")).toString());
                        socket->write(writeLine(buildReply(id, QJsonValue())));
                    } else if (target == QLatin1String("a") || target == QLatin1String("a.b")) {
                        const QJsonArray functions = target == QLatin1String("a")
                            ? QJsonArray{function("c.d"), function("b.e"), function("b.x"), function("--quiet")}
                            : QJsonArray{function("e")};
                        socket->write(writeLine(buildReply(id, QJsonObject{{QStringLiteral("functions"), functions}})));
                    } else {
                        socket->write(writeLine(buildError(id, QLatin1String(ErrorCode::NoSuchTarget),
                                                           QStringLiteral("no target '%1'").arg(target))));
                    }
                }
            });
        });
        QVERIFY(server.listen(place.sockPath));
        const auto run = [&place](const char* line,
                                  const std::function<void(QProcess&)>& onStart = & QProcess::closeWriteChannel) {
            return runCli(words(QString::fromLatin1(line)), place.sockPath, place.dir.path(), onStart);
        };
        QCOMPARE(run("call a.c.d 3").exitCode, 0);
        QCOMPARE(run("call a.b.e 3").exitCode, 0); // the longest target
        QCOMPARE(run("a c.d 3").exitCode, 0);
        QCOMPARE(run("call a.b.x 3").exitCode, 0); // "a.b" has no x
        QCOMPARE(run("batch",
                     [](QProcess& process) {
                         process.write("call a.c.d 3\n");
                         process.closeWriteChannel();
                     })
                     .exitCode,
                 0);
        const QStringList expected{QStringLiteral("a/c.d"), QStringLiteral("a.b/e"), QStringLiteral("a/c.d"),
                                   QStringLiteral("a/b.x"), QStringLiteral("a/c.d")};
        QCOMPARE(calls, expected);
        const Result missing = run("call x.y.z");
        QCOMPARE(missing.exitCode, 1);
        QVERIFY2(missing.err.contains(QStringLiteral("no target 'x.y'")), qPrintable(missing.err));
        for (const char* const line : {"call a.b.none", "call a.b.none --help", "help a.b.none"}) {
            const Result none = run(line);
            QCOMPARE(none.exitCode, 1);
            QVERIFY2(none.err.contains(QStringLiteral("NO_SUCH_FN: target 'a.b' has no function")),
                     qPrintable(none.err));
        }
        QVERIFY(run("help a.b.x").out.startsWith(QStringLiteral("a.b.x <n>\n")));
        QVERIFY(run("help a.c.d").out.startsWith(QStringLiteral("a.c.d <n>\n")));
        QCOMPARE(run("call a.c.d --help").out, run("help a.c.d").out);

        // A name that is an option is no candidate, and a negative number is.
        const auto offers = [&run](const char* line) {
            QStringList found;
            const QStringList lines = run(line).out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString& text : lines) {
                found.append(text.section(QLatin1Char('\t'), 1, 1));
            }
            return found;
        };
        QCOMPARE(offers("completion --candidates zsh -- call a.c"), QStringList{QStringLiteral("a.c.d")});
        QCOMPARE(offers("completion --candidates zsh -- call a.c.d 3"), QStringList{QStringLiteral("3")});
        QCOMPARE(offers("completion --candidates zsh -- call a.b.x 3"), QStringList{QStringLiteral("3")});
        QCOMPARE(offers("completion --candidates zsh -- a -").filter(QStringLiteral("--quiet")).size(), 1);
        QCOMPARE(offers("completion --candidates zsh -- call --q"), QStringList{QStringLiteral("--quiet")});
        const QStringList numbers{QStringLiteral("-1"), QStringLiteral("-2")};
        QCOMPARE(offers("completion --candidates zsh -- a c.d -").mid(0, 2), numbers);
    }

    void aHostSwitchesThemOff()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const QString host = QStringLiteral("host ctl");
        const QStringList off{QStringLiteral("help"), QStringLiteral("completion")};
        for (const QString& command : off) {
            QVERIFY(PhosphorIpcCli::isCommand(command));
            QCOMPARE(PhosphorIpcCli::runCommand(host, command, {QStringLiteral("theme")}, fixture.sockPath, off), 2);
        }
        QCOMPARE(PhosphorIpcCli::runCommand(host, QStringLiteral("help"), {QStringLiteral("theme")}, fixture.sockPath),
                 0);
        // --help goes with it, and the call does not run.
        const QStringList call{QStringLiteral("setMode"), QStringLiteral("dark"), QStringLiteral("--help")};
        QCOMPARE(PhosphorIpcCli::runCommand(host, QStringLiteral("theme"), call, fixture.sockPath, off), 2);
        QCOMPARE(PhosphorIpcCli::runCommand(host, QStringLiteral("theme"), call, fixture.sockPath), 0);
        QCOMPARE(fixture.theme.runs, QStringList());
        // "host ctl" is no program of its own, but its own script can ask for the candidates.
        QCOMPARE(
            PhosphorIpcCli::runCommand(host, QStringLiteral("completion"), {QStringLiteral("bash")}, fixture.sockPath),
            2);
        QCOMPARE(PhosphorIpcCli::runCommand(
                     host, QStringLiteral("completion"),
                     {QStringLiteral("--candidates"), QStringLiteral("zsh"), QStringLiteral("--"), QString()},
                     fixture.sockPath),
                 0);
        qputenv("IPC_CLI_TEST_DISABLED", "help,schema");
        const auto reset = qScopeGuard([] {
            qunsetenv("IPC_CLI_TEST_DISABLED");
        });
        const QStringList first = ::candidates(fixture, "zsh", {QString()});
        QVERIFY(first.contains(QStringLiteral("word list")));
        QVERIFY(!first.contains(QStringLiteral("word help")));
        QVERIFY(!first.contains(QStringLiteral("word schema")));
        QCOMPARE(::candidates(fixture, "zsh", words(QStringLiteral("schema --a"))), QStringList());
        // A host has no script and no --version.
        qputenv("IPC_CLI_TEST_NAME", "host ctl");
        const auto resetName = qScopeGuard([] {
            qunsetenv("IPC_CLI_TEST_NAME");
        });
        QCOMPARE(::candidates(fixture, "zsh", {QStringLiteral("c")}), QStringList{QStringLiteral("word call")});
        QCOMPARE(::candidates(fixture, "zsh", {QStringLiteral("--v")}), QStringList());
        QVERIFY(!::candidates(fixture, "zsh", {QStringLiteral("list"), QStringLiteral("-")})
                     .contains(QStringLiteral("word --help")));
    }

    void candidates_data()
    {
        QTest::addColumn<QString>("line");
        QTest::addColumn<QStringList>("expected");
        // The last word is the one at the cursor, and _ is an empty one.
        const auto row = [](const char* line, const QStringList& expected) {
            QTest::newRow(line) << QString::fromLatin1(line) << expected;
        };
        const QString mode = QStringLiteral("word dark|word light|word high contrast");
        const auto list = [](const char* values) {
            return QString::fromLatin1(values).split(QLatin1Char('|'), Qt::SkipEmptyParts);
        };
        row("_",
            list("word call|word list|word schema|word subscribe|word batch|word help|word completion"
                 "|word dotted.name|word theme"));
        row("th", list("word theme"));
        row("call th", list("part theme."));
        row("call theme.set", list("word theme.setMode|word theme.setSizes"));
        row("call dotted.name.", list("word dotted.name.run"));
        row("theme st", list("word status"));
        row("theme setMode _", mode.split(QLatin1Char('|')));
        row("call theme.setMode l", list("word light"));
        row("call theme.setMode dark _", list("word true|word false"));
        row("theme setMode dark true _", {});
        row("theme setMode --timeout 5 d", list("word dark"));
        row("theme setMode --timeout _", {});
        row("theme setMode --arg _", list("part mode=|part save="));
        row("theme setMode -a mode=l", list("word mode=light"));
        row("theme setMode --arg=s", list("part --arg=save="));
        row("theme setMode --arg=save=t", list("word --arg=save=true"));
        row("theme setMode dark --string _", list("part save="));
        row("theme setMode --arg save=true --arg _", list("part mode="));
        row("theme setMode --arg mode=dark _", {});
        row("theme setMode -- l", list("word light"));
        row("theme setMode -- -", {});
        row("theme focus _", {});
        row("theme setMode --t", list("word --timeout"));
        row("subscribe _", list("part dotted.name.|part theme."));
        row("subscribe theme.", list("word theme.modeChanged|word theme.reset|word theme.*"));
        row("subscribe theme.reset theme.r", {});
        row("subscribe --",
            list("word --count|word --timeout|word --initial|word --reconnect|word --help"
                 "|word --socket|word --quiet|word --field"));
        row("subscribe --initial --i", {});
        row("list _", {});
        row("list --a", list("word --all"));
        // Only what the subcommand takes.
        row("list --", list("word --all|word --help|word --socket|word --quiet"));
        row("help --", list("word --help|word --socket|word --quiet"));
        row("schema --", list("word --help|word --socket|word --quiet|word --compact|word --field"));
        row("batch --k", list("word --keep-going"));
        row("schema t", list("word theme"));
        row("schema theme _", {});
        row("help theme", list("word theme|part theme."));
        row("help theme.mode", list("word theme.modeChanged"));
        row("completion _", list("word bash|word zsh|word fish"));
        row("--v", list("word --version"));
        row("--socket _", {QStringLiteral("files ")});
        row("--socket=/x", {QStringLiteral("files --socket=")});
        row("--field _", {});
        // The words name another socket.
        row("--socket /none/x.sock th", {});
        row("nothing _", {});
    }
    void candidates()
    {
        QFETCH(QString, line);
        QFETCH(QStringList, expected);
        HelpFixture fixture;
        QVERIFY(fixture.start());
        QStringList typed = words(line);
        if (typed.last() == QLatin1String("_")) {
            typed.last().clear();
        }
        QCOMPARE(::candidates(fixture, "zsh", typed), expected);
        QCOMPARE(fixture.theme.runs, QStringList());
    }

    // The shell gives a variable as it stands on the line.
    void candidatesOfASocketInAVariable()
    {
        HelpFixture fixture;
        QVERIFY(fixture.start());
        const QString name = QFileInfo(fixture.sockPath).fileName();
        QCOMPARE(QFileInfo(fixture.sockPath).path(), fixture.dir.path());
        const auto ask = [&fixture](const QString& option) {
            return runCli(QStringList{QStringLiteral("completion"), QStringLiteral("--candidates"),
                                      QStringLiteral("zsh"), QStringLiteral("--"), option, QStringLiteral("th")},
                          fixture.dir.filePath(QStringLiteral("none.sock")), fixture.dir.path())
                .out;
        };
        const QString found = QStringLiteral("word\ttheme\ttarget\n");
        QCOMPARE(ask(QStringLiteral("--socket=$XDG_RUNTIME_DIR/") + name), found);
        QCOMPARE(ask(QStringLiteral("--socket=${XDG_RUNTIME_DIR}/") + name), found);
        // It runs nothing.
        QCOMPARE(ask(QStringLiteral("--socket=$(echo $XDG_RUNTIME_DIR)/") + name), QString());
    }

    void candidatesOfBash_data()
    {
        QTest::addColumn<QString>("line");
        QTest::addColumn<QString>("replaced");
        QTest::addColumn<QStringList>("expected");
        const auto row = [](const char* line, const char* replaced, const QStringList& expected) {
            QTest::newRow(line) << QString::fromLatin1(line) << QString::fromLatin1(replaced) << expected;
        };
        row("x theme st", "st", {QStringLiteral("word status")});
        row("x theme setMode h", "h", {QStringLiteral("word high\\ contrast")});
        row("x theme setMode 'h", "h", {QStringLiteral("word high contrast")});
        row("x theme setMode \"high c", "high c", {QStringLiteral("word high contrast")});
        row("x theme setMode high\\ c", "high\\ c", {QStringLiteral("word high\\ contrast")});
        // readline replaces only what follows the "=".
        row("x theme setMode --arg mode=d", "d", {QStringLiteral("word dark")});
        row("x theme setMode --arg=mode=", "",
            {QStringLiteral("word dark"), QStringLiteral("word light"), QStringLiteral("word high\\ contrast")});
        row("x subscribe theme.*", "theme.*", {QStringLiteral("word theme.\\*")});
        row("x", "x", {});
    }
    void candidatesOfBash()
    {
        QFETCH(QString, line);
        QFETCH(QString, replaced);
        QFETCH(QStringList, expected);
        HelpFixture fixture;
        QVERIFY(fixture.start());
        QCOMPARE(::candidates(fixture, "bash", {line, replaced}), expected);
    }

    void candidatesWithoutAServer()
    {
        HelpFixture fixture; // not started
        QVERIFY(fixture.valid());
        QCOMPARE(::candidates(fixture, "zsh", {QString()}),
                 words(QStringLiteral("call list schema subscribe batch help completion"))
                     .replaceInStrings(QRegularExpression(QStringLiteral("^")), QStringLiteral("word ")));
        QCOMPARE(::candidates(fixture, "zsh", {QStringLiteral("call"), QString()}), QStringList());
        QCOMPARE(::candidates(fixture, "zsh", {QStringLiteral("list"), QStringLiteral("--a")}),
                 QStringList{QStringLiteral("word --all")});

        // A server that does not answer holds the shell for a short time only.
        QLocalServer silent;
        QVERIFY(silent.listen(fixture.sockPath));
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(::candidates(fixture, "zsh", {QStringLiteral("call"), QString()}), QStringList());
        QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
    }

    // Names of a server that would break the line, or run in the shell.
    void candidatesAreSafe()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Plain plain;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("a\nb"), &plain));
        QVERIFY(fixture.router.registerTarget(QStringLiteral("a$(touch x);'"), &plain));
        QVERIFY(fixture.router.start(fixture.sockPath));
        const auto run = [&fixture](const char* shell, const QStringList& line) {
            return runCli(QStringList{QStringLiteral("completion"), QStringLiteral("--candidates"),
                                      QString::fromLatin1(shell), QStringLiteral("--")}
                              + line,
                          fixture.sockPath, fixture.dir.path())
                .out;
        };
        QCOMPARE(run("zsh", {QStringLiteral("a")}), QStringLiteral("word\ta$(touch x);'\ttarget\n"));
        QCOMPARE(run("bash", {QStringLiteral("x a"), QStringLiteral("a")}),
                 QStringLiteral("word\ta\\$\\(touch\\ x\\)\\;\\'\ttarget\n"));
        QCOMPARE(run("bash", {QStringLiteral("x 'a"), QStringLiteral("a")}), QString());
        QCOMPARE(run("bash", {QStringLiteral("x \"a"), QStringLiteral("a")}), QString());
    }

    void completionUsage()
    {
        QTemporaryDir dir;
        const auto code = [&dir](const char* line) {
            return runCli(words(QString::fromLatin1(line)), {}, dir.path()).exitCode;
        };
        QCOMPARE(code("completion"), 2);
        QCOMPARE(code("completion tcsh"), 2);
        QCOMPARE(code("completion bash --field x"), 2);
        QCOMPARE(code("completion bash zsh"), 2);
        QCOMPARE(code("completion --candidates bash --"), 2);
        for (const char* const shell : {"bash", "zsh", "fish"}) {
            // The build of a package has no server.
            const Result script = runCli({QStringLiteral("completion"), QString::fromLatin1(shell)}, {}, dir.path());
            QCOMPARE(script.exitCode, 0);
            QVERIFY(script.out.contains(QStringLiteral("ipc-cli-test-ctl")));
            QVERIFY(!script.out.contains(QLatin1Char('@') + QStringLiteral("NAME")));
            QVERIFY(!script.out.contains(QLatin1Char('@') + QStringLiteral("FUNCTION")));
        }
    }

    // Each of these presses Tab in a real shell. The router then gets the
    // call, so the whole line is right.
    void bash()
    {
        // A bash without readline, as some builds have it, has no "bind".
        if (QProcess::execute(QStringLiteral("bash"),
                              {QStringLiteral("-c"), QStringLiteral("type bind complete >/dev/null 2>&1")})
            != 0) {
            QSKIP("no bash with completion");
        }
        HelpFixture fixture;
        QVERIFY(fixture.start());
        Shell shell;
        QVERIFY(shell.start(words(QStringLiteral("bash --norc --noprofile -i")), fixture));
        pressesTab(shell, fixture,
                   "PS1=; bind 'set enable-bracketed-paste off'; source <(ipc-cli-test-ctl completion bash)");
        if (QTest::currentTestFailed()) {
            return;
        }
        // readline splits this word at the "=".
        shell.type("ipc-cli-test-ctl theme setMode --arg mo\t");
        QVERIFY2(shell.shows("mode="), shell.seen().constData());
        shell.type("li\t");
        QVERIFY2(shell.shows("light "), shell.seen().constData());
        shell.type("\n");
        QTRY_COMPARE(fixture.theme.modes.value(2), QStringLiteral("light"));
    }

    void zsh_data()
    {
        QTest::addColumn<QByteArray>("setup");
        QTest::newRow("source") << QByteArray("compinit -u -D; source <(ipc-cli-test-ctl completion zsh)");
        // As a package installs it.
        QTest::newRow("installed") << QByteArray(
            "mkdir ~/site; ipc-cli-test-ctl completion zsh > ~/site/_ipc-cli-test-ctl; fpath=(~/site $fpath); "
            "compinit -u -D");
    }
    void zsh()
    {
        QFETCH(QByteArray, setup);
        if (QStandardPaths::findExecutable(QStringLiteral("zsh")).isEmpty()) {
            QSKIP("zsh is not installed");
        }
        HelpFixture fixture;
        QVERIFY(fixture.start());
        Shell shell;
        QVERIFY(shell.start(words(QStringLiteral("zsh -f -i")), fixture));
        pressesTab(shell, fixture, "PROMPT=; unsetopt zle_bracketed_paste; autoload -U compinit; " + setup);
        if (QTest::currentTestFailed()) {
            return;
        }
        shell.type("ipc-cli-test-ctl theme setMode --arg mo\t");
        QVERIFY2(shell.shows("mode="), shell.seen().constData());
        shell.type("li\t");
        QVERIFY2(shell.shows("ght"), shell.seen().constData());
        shell.type("\n");
        QTRY_COMPARE(fixture.theme.modes.value(2), QStringLiteral("light"));
    }

    void fish()
    {
        // The script needs "commandline -x" of fish 4.
        if (QStandardPaths::findExecutable(QStringLiteral("fish")).isEmpty()
            || QProcess::execute(QStringLiteral("fish"),
                                 {QStringLiteral("--no-config"), QStringLiteral("-c"),
                                  QStringLiteral("string match -qr '^([4-9]|[1-9][0-9])\\.' -- $version")})
                != 0) {
            QSKIP("fish 4 or later is not installed");
        }
        HelpFixture fixture;
        QVERIFY(fixture.start());
        // fish completes a line without a terminal.
        const auto complete = [&fixture](const QString& line) {
            QProcess process;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            const QString bin = fixture.dir.filePath(QStringLiteral("bin"));
            QDir().mkpath(bin);
            QFile::link(QStringLiteral(PHOSPHOR_IPC_CLI_FIXTURE), bin + QStringLiteral("/ipc-cli-test-ctl"));
            env.insert(QStringLiteral("PATH"), bin + QLatin1Char(':') + env.value(QStringLiteral("PATH")));
            env.insert(QStringLiteral("IPC_CLI_TEST_SOCKET"), fixture.sockPath);
            env.insert(QStringLiteral("HOME"), fixture.dir.path());
            env.insert(QStringLiteral("XDG_CONFIG_HOME"), fixture.dir.path());
            env.insert(QStringLiteral("COMPLETED_LINE"), line);
            process.setProcessEnvironment(env);
            QSignalSpy finished(&process, &QProcess::finished);
            process.start(
                QStringLiteral("fish"),
                {QStringLiteral("--no-config"), QStringLiteral("-c"),
                 QStringLiteral("ipc-cli-test-ctl completion fish | source; complete -C \"$COMPLETED_LINE\"")});
            if (!process.waitForStarted() || !finished.wait(20000)) {
                return QStringList{QStringLiteral("fish did not end")};
            }
            const QByteArray errors = process.readAllStandardError();
            if (!errors.isEmpty()) {
                return QStringList{QString::fromUtf8(errors)};
            }
            return QString::fromUtf8(process.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        };
        const QString program = QStringLiteral("ipc-cli-test-ctl ");
        QCOMPARE(complete(program + QStringLiteral("call theme.setM")),
                 QStringList{QStringLiteral("theme.setMode\tSets the mode.")});
        QCOMPARE(complete(program + QStringLiteral("theme setMode d")),
                 QStringList{QStringLiteral("dark\tThe new mode.")});
        QCOMPARE(complete(program + QStringLiteral("theme setMode 'high c")).value(0).section(QLatin1Char('\t'), 0, 0),
                 QStringLiteral("high contrast"));
        QCOMPARE(complete(program + QStringLiteral("theme setMode --arg mode=li")),
                 QStringList{QStringLiteral("mode=light\tThe new mode.")});
        QCOMPARE(complete(program + QStringLiteral("list --al")).value(0).section(QLatin1Char('\t'), 0, 0),
                 QStringLiteral("--all"));
        QFile file(fixture.dir.filePath(QStringLiteral("other.sock")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QString path = file.fileName();
        for (const QString& start : {QStringLiteral("--socket "), QStringLiteral("--socket=")}) {
            const QString found = complete(program + start + path.chopped(6)).value(0).section(QLatin1Char('\t'), 0, 0);
            QVERIFY2(found.endsWith(path) && found.size() <= path.size() + 9, qPrintable(found));
        }
        QCOMPARE(fixture.theme.runs, QStringList());
    }

private:
    // Loads the script, and completes a function, a value of it, and a value
    // with a space.
    static void pressesTab(Shell& shell, HelpFixture& fixture, const QByteArray& setup)
    {
        // The echo of the line does not have the whole word.
        shell.type(setup + "; printf 'REA%s\\n' DY\n");
        QVERIFY2(shell.shows("READY"), shell.seen().constData());
        shell.type("ipc-cli-test-ctl the\t");
        QVERIFY2(shell.shows("me"), shell.seen().constData());
        shell.type("setM\t");
        QVERIFY2(shell.shows("ode"), shell.seen().constData());
        shell.type("da\t");
        QVERIFY2(shell.shows("rk"), shell.seen().constData());
        shell.type("\n");
        QTRY_COMPARE(fixture.theme.modes, QStringList{QStringLiteral("dark")});
        shell.type("ipc-cli-test-ctl call theme.setM\t");
        QVERIFY2(shell.shows("ode"), shell.seen().constData());
        shell.type("hi\t");
        QVERIFY2(shell.shows("contrast"), shell.seen().constData());
        shell.type("\n");
        QTRY_COMPARE(fixture.theme.modes.value(1), QStringLiteral("high contrast"));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcCliHelp)
#include "test_phosphor_ipc_cli_help.moc"
