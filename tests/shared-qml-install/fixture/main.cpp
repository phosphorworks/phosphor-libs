// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Loads Fixture.Module from the import directory given as the first argument
// and prints what the QML engine reads. fixture_host (FIXTURE_LINKS_MODULE)
// first sets the module's state through the backing library. fixture_loader
// links no part of the module, so the engine must load its plugin.

#ifdef FIXTURE_LINKS_MODULE
#include "fixturestate.h"
#endif

#include <QCoreApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTextStream>

#include <memory>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    if (argc < 2) {
        out << "usage: " << argv[0] << " <import directory>\n";
        return 2;
    }
#ifdef FIXTURE_LINKS_MODULE
    FixtureState::setValue(42);
#endif
    QQmlEngine engine;
    engine.addImportPath(QString::fromLocal8Bit(argv[1]));
    QQmlComponent component(&engine);
    component.setData("import Fixture.Module\nProbe {}\n", QUrl());
    std::unique_ptr<QObject> probe(component.create());
    if (!probe) {
        out << component.errorString() << '\n';
        return 1;
    }
    out << "answer " << probe->property("answer").toInt() << '\n';
    return 0;
}
