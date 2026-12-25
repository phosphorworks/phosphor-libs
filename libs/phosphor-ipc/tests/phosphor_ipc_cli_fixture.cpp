// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A program of an app, as examplectl would be one, for test_phosphor_ipc_cli
// and test_phosphor_ipc_cli_help. Its
// app is "ipc-cli-test", so its socket is $IPC_CLI_TEST_SOCKET. $IPC_CLI_TEST_NAME
// gives it another name.

#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QString>
#include <QStringList>

int main(int argc, char** argv)
{
    PhosphorIpcCli::Program program = PhosphorIpcCli::programForApp(
        qEnvironmentVariable("IPC_CLI_TEST_NAME", QStringLiteral("ipc-cli-test-ctl")), QStringLiteral("ipc-cli-test"),
        QStringLiteral("1.2.3"), QStringLiteral("Controls the test router."));
    program.disabledCommands =
        qEnvironmentVariable("IPC_CLI_TEST_DISABLED").split(QLatin1Char(','), Qt::SkipEmptyParts);
    return PhosphorIpcCli::run(program, argc, argv);
}
