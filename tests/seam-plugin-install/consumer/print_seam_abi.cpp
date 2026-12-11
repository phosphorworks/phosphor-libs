// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Prints each entry of the "Abi" stamp of the plugin named on the command
// line, one per line, without loading it. Exits 1 when it has none.

#include <QCoreApplication>
#include <QJsonArray>
#include <QPluginLoader>

#include <cstdio>

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    if (argc != 2) {
        std::fputs("usage: print_seam_abi <plugin>\n", stderr);
        return 2;
    }
    const QJsonArray stamp =
        QPluginLoader(QString::fromLocal8Bit(argv[1])).metaData().value(QLatin1String("Abi")).toArray();
    if (stamp.isEmpty()) {
        std::fputs("the plugin has no \"Abi\" stamp\n", stderr);
        return 1;
    }
    for (const auto& entry : stamp) {
        std::printf("%s\n", qPrintable(entry.toString()));
    }
    return 0;
}
