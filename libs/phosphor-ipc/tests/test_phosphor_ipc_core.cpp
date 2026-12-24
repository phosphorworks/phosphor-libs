// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// PhosphorIpcCore alone, as a program without a QML engine uses it: a
// router, a C++ target and a client. The CMake file links nothing else of
// this library, and the process must not load QtQml.

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonValue>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>
#include <QtCore/qtclasshelpermacros.h>

#include <optional>

#include <link.h> // dl_iterate_phdr

using namespace PhosphorIpc;

namespace {

struct Celsius
{
    int degrees = 0;
};

class Echo : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE QString say(const QString& text)
    {
        return text;
    }
};

QList<QByteArray> loadedLibraries()
{
    QList<QByteArray> names;
    ::dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* data) {
            static_cast<QList<QByteArray>*>(data)->append(QByteArray(info->dlpi_name));
            return 0;
        },
        &names);
    return names;
}

} // namespace

class TestPhosphorIpcCore : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void callsWithoutQml()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("s"));
        Echo echo;
        IpcRouter router;
        QVERIFY(router.registerTarget(QStringLiteral("echo"), &echo));
        QVERIFY(router.start(path));

        IpcClient client;
        QVERIFY(client.connectToServer(path));
        std::optional<QJsonValue> result;
        client.call(QStringLiteral("echo"), QStringLiteral("say"), {QStringLiteral("hello")},
                    [&result](const IpcReply& reply) {
                        result = reply.result;
                    });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(*result, QJsonValue(QStringLiteral("hello")));

        bool sawCore = false;
        const QList<QByteArray> libraries = loadedLibraries();
        for (const QByteArray& library : libraries) {
            sawCore = sawCore || library.contains("libPhosphorIpcCore");
            QVERIFY2(!library.contains("Qt6Qml") && !library.contains("Qt6Quick"), library.constData());
        }
        QVERIFY(sawCore);
    }

    void registerVariantConverter_convertsTheType()
    {
        const QVariant value = QVariant::fromValue(Celsius{21});
        // Without a converter: QVariant::toString(), which has no form for it.
        QCOMPARE(variantToJson(value), QJsonValue(QString()));

        registerVariantConverter(QMetaType::fromType<Celsius>(), [](const QVariant& v) {
            return QVariant(v.value<Celsius>().degrees);
        });
        QCOMPARE(variantToJson(value), QJsonValue(21));
        QCOMPARE(variantToJson(QVariantList{value, 1}), QJsonValue(QJsonArray{21, 1}));

        // A converter that gives the same type back has no JSON form for it.
        registerVariantConverter(QMetaType::fromType<Celsius>(), [](const QVariant& v) {
            return v;
        });
        QCOMPARE(variantToJson(value), QJsonValue(QJsonValue::Null));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcCore)
#include "test_phosphor_ipc_core.moc"
