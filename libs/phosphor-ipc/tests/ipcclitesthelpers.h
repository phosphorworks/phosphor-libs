// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Runs the program of phosphor_ipc_cli_fixture.cpp as a child process.

#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalSpy>
#include <QString>
#include <QStringList>

#include <functional>

namespace PhosphorIpcTests {

struct Result
{
    int exitCode = -1;
    QString out;
    QString err;
};

// Runs the fixture with `args`, with IPC_CLI_TEST_SOCKET set to `socket`
// (unset when empty) and XDG_RUNTIME_DIR set to `runtime`. `onStart` gets the
// process, whose input is empty without it.
inline Result runCli(const QStringList& args, const QString& socket, const QString& runtime,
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

} // namespace PhosphorIpcTests
