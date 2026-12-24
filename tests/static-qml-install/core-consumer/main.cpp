// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QCoreApplication>

int main(int argc, char** argv)
{
    const QCoreApplication application(argc, argv);
    const PhosphorIpc::IpcClient client;
    const PhosphorIpc::IpcRouter router;
    return router.listTargets().isEmpty() ? 0 : 1;
}
