// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPaths/QmlRuntime.h>

#include <QTest>
#include <QVersionNumber>

class TestQmlRuntime : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        qunsetenv("QV4_GC_TIMELIMIT");
    }

    void cleanup()
    {
        qunsetenv("QV4_GC_TIMELIMIT");
    }

    /// Below 6.12.2 the collector runs in one step.
    void beforeTheFix_turnsTheIncrementalCollectorOff_data()
    {
        QTest::addColumn<QVersionNumber>("runtime");
        QTest::newRow("6.8.0") << QVersionNumber(6, 8, 0);
        QTest::newRow("6.12.0") << QVersionNumber(6, 12, 0);
        QTest::newRow("6.12.1") << QVersionNumber(6, 12, 1);
    }
    void beforeTheFix_turnsTheIncrementalCollectorOff()
    {
        QFETCH(QVersionNumber, runtime);
        QVERIFY(PhosphorPaths::applyQmlRuntimeFixes(runtime));
        QCOMPARE(qgetenv("QV4_GC_TIMELIMIT"), QByteArrayLiteral("0"));
    }

    /// From 6.12.2 on, the collector keeps its default.
    void withTheFix_changesNothing_data()
    {
        QTest::addColumn<QVersionNumber>("runtime");
        QTest::newRow("6.12.2") << QVersionNumber(6, 12, 2);
        QTest::newRow("6.13.0") << QVersionNumber(6, 13, 0);
        QTest::newRow("7.0.0") << QVersionNumber(7, 0, 0);
        QTest::newRow("unknown") << QVersionNumber();
    }
    void withTheFix_changesNothing()
    {
        QFETCH(QVersionNumber, runtime);
        QVERIFY(!PhosphorPaths::applyQmlRuntimeFixes(runtime));
        QVERIFY(!qEnvironmentVariableIsSet("QV4_GC_TIMELIMIT"));
    }

    /// A number that the user set stays.
    void userValue_stays_data()
    {
        QTest::addColumn<QByteArray>("value");
        QTest::newRow("time limit") << QByteArrayLiteral("20");
        QTest::newRow("zero") << QByteArrayLiteral("0");
        QTest::newRow("negative") << QByteArrayLiteral("-1");
    }
    void userValue_stays()
    {
        QFETCH(QByteArray, value);
        QVERIFY(qputenv("QV4_GC_TIMELIMIT", value));
        QVERIFY(!PhosphorPaths::applyQmlRuntimeFixes(QVersionNumber(6, 12, 1)));
        QCOMPARE(qgetenv("QV4_GC_TIMELIMIT"), value);
    }

    /// The engine reads an empty value or another text as unset and collects
    /// incrementally, so the fix replaces it.
    void unreadableValue_isReplaced_data()
    {
        QTest::addColumn<QByteArray>("value");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("text") << QByteArrayLiteral("abc");
    }
    void unreadableValue_isReplaced()
    {
        QFETCH(QByteArray, value);
        QVERIFY(qputenv("QV4_GC_TIMELIMIT", value));
        QVERIFY(PhosphorPaths::applyQmlRuntimeFixes(QVersionNumber(6, 12, 1)));
        QCOMPARE(qgetenv("QV4_GC_TIMELIMIT"), QByteArrayLiteral("0"));
    }

    /// Without an argument, it reads the version of the Qt that runs.
    void runningQt_decides()
    {
        const bool affected = QVersionNumber::fromString(QString::fromLatin1(qVersion())) < QVersionNumber(6, 12, 2);
        QCOMPARE(PhosphorPaths::applyQmlRuntimeFixes(), affected);
        QCOMPARE(qEnvironmentVariableIsSet("QV4_GC_TIMELIMIT"), affected);
    }
};

QTEST_GUILESS_MAIN(TestQmlRuntime)
#include "test_qml_runtime.moc"
