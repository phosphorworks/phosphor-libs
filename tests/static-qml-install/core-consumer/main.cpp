// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcDescriptorChannel.h>
#include <PhosphorIpc/IpcReconnectingClient.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/SingleInstanceSocket.h>

#include <QCoreApplication>
#include <QString>

int main(int argc, char** argv)
{
    const QCoreApplication application(argc, argv);
    const PhosphorIpc::IpcClient client;
    const PhosphorIpc::IpcReconnectingClient reconnecting(QStringLiteral("/nonexistent/a.sock"));
    const PhosphorIpc::SingleInstanceSocket instance(QStringLiteral("/nonexistent/b.sock"));
    const PhosphorIpc::IpcDescriptorServer descriptorServer;
    const PhosphorIpc::IpcDescriptorClient descriptorClient(QStringLiteral("/nonexistent/c.sock"));
    const PhosphorIpc::IpcRouter router;
    return router.listTargets().isEmpty() ? 0 : 1;
}
