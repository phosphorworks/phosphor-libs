// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QObject>
#include <QtQml/qqmlregistration.h>

#if defined(FIXTURE_BUILDING)
#define FIXTURE_EXPORT Q_DECL_EXPORT
#else
#define FIXTURE_EXPORT Q_DECL_IMPORT
#endif

/// State that the program sets through the backing library and the QML
/// engine reads through the module. One copy only when both use the same
/// library.
class FIXTURE_EXPORT FixtureState : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(int value READ value CONSTANT)

public:
    using QObject::QObject;

    static void setValue(int value);
    int value() const;
};
