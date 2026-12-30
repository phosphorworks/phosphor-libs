// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Compatibility of the org.phosphor.control QML kit with Qt Quick Controls
// styles: a pixel-sized style whose Slider exposes a built-in valueVisible
// readout and whose Label binds font.pixelSize, and a point-sized style whose
// Label binds font: Kirigami.Theme.defaultFont and font.pointSize.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <utility>

namespace {

bool writeFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return file.write(content) == content.size();
}

bool createPixelStyle(const QString& rootPath)
{
    const QString styleDir = QDir(rootPath).filePath(QStringLiteral("PixelStyle"));
    if (!QDir().mkpath(styleDir)) {
        return false;
    }
    return writeFile(styleDir + QStringLiteral("/qmldir"),
                     "module PixelStyle\n"
                     "import QtQuick.Controls.Basic auto\n"
                     "Label 2.15 Label.qml\n"
                     "Slider 2.15 Slider.qml\n")
        && writeFile(styleDir + QStringLiteral("/Label.qml"),
                     "import QtQuick\n"
                     "import QtQuick.Templates as T\n"
                     "T.Label {\n"
                     "    font.family: \"Style Family\"\n"
                     "    font.pixelSize: 24\n"
                     "    font.weight: Font.Medium\n"
                     "    font.italic: true\n"
                     "}\n")
        && writeFile(styleDir + QStringLiteral("/Slider.qml"),
                     "import QtQuick\n"
                     "import QtQuick.Templates as T\n"
                     "T.Slider {\n"
                     "    property bool valueVisible: true\n"
                     "}\n");
}

bool createPointStyle(const QString& rootPath)
{
    const QString styleDir = QDir(rootPath).filePath(QStringLiteral("PointStyle"));
    if (!QDir().mkpath(styleDir)) {
        return false;
    }
    return writeFile(styleDir + QStringLiteral("/qmldir"),
                     "module PointStyle\n"
                     "import QtQuick.Controls.Basic auto\n"
                     "PointLabelBase 2.15 PointLabelBase.qml\n"
                     "Label 2.15 Label.qml\n")
        && writeFile(styleDir + QStringLiteral("/PointLabelBase.qml"),
                     "import QtQuick\n"
                     "import QtQuick.Templates as T\n"
                     "import org.kde.kirigami as Kirigami\n"
                     "T.Label {\n"
                     "    font: Kirigami.Theme.defaultFont\n"
                     "}\n")
        && writeFile(styleDir + QStringLiteral("/Label.qml"),
                     "import QtQuick\n"
                     "PointLabelBase {\n"
                     "    font.family: \"Point Family\"\n"
                     "    font.pointSize: 18\n"
                     "    font.weight: Font.Medium\n"
                     "    font.italic: true\n"
                     "}\n");
}

QQuickItem* findByObjectName(QQuickItem* item, const QString& name)
{
    if (!item) {
        return nullptr;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* const child : children) {
        if (child->objectName() == name) {
            return child;
        }
        if (QQuickItem* const found = findByObjectName(child, name)) {
            return found;
        }
    }
    return nullptr;
}

QQuickItem* findByText(QQuickItem* item, const QString& text)
{
    if (!item) {
        return nullptr;
    }
    if (item->property("text").toString() == text) {
        return item;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* const child : children) {
        if (QQuickItem* const found = findByText(child, text)) {
            return found;
        }
    }
    return nullptr;
}

constexpr const char* kSmallTextWindowQml = R"(
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.phosphor.control

ApplicationWindow {
    property int expectedSmallPixelSize: Math.max(1, Math.min(Kirigami.Theme.smallFont.pixelSize, Kirigami.Theme.defaultFont.pixelSize))
    property int bodyPixelSize: bodyLabel.font.pixelSize

    width: 600
    height: 200

    ColumnLayout {
        Label {
            id: bodyLabel
            objectName: "bodyLabel"
            text: "Body text"
        }
        SettingsRow {
            objectName: "row"
            title: "Row title"
            description: "Row description"
        }
        ExtensionFrame {
            objectName: "frame"
            extensionId: "test"
            moduleName: "Test"
            modulePageId: ""
            qmlSource: ""
            domain: null
            failed: true
            moduleFailed: false
            disabledAfterCrash: false
            error: "failed"
            settingsApp: null
        }
    }
}
)";

} // namespace

class TestStyleCompat : public QObject
{
    Q_OBJECT

public:
    explicit TestStyleCompat(QString styleImportRoot)
        : m_styleImportRoot(std::move(styleImportRoot))
    {
    }

private Q_SLOTS:
    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Both point size and pixel size set")));
    }

    void settingsSliderDisablesStyleValueReadout()
    {
        QQmlEngine engine;
        engine.addImportPath(m_styleImportRoot);
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQuick
import QtQuick.Controls
import org.phosphor.control

Item {
    Slider {
        id: bareSlider
        objectName: "bareSlider"
    }
    SettingsSlider {
        id: settingsSlider
        objectName: "settingsSlider"
        from: 0
        to: 100
        value: 50
        valueSuffix: "%"
    }
}
)",
                          QUrl(QStringLiteral("qrc:/test/StyleCompatSlider.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const item = qobject_cast<QQuickItem*>(root.get());
        QVERIFY(item);

        // Confirm the fixture style is active and defaults valueVisible to true.
        QQuickItem* const bareSlider = findByObjectName(item, QStringLiteral("bareSlider"));
        QVERIFY(bareSlider);
        QVERIFY(bareSlider->property("valueVisible").isValid());
        QCOMPARE(bareSlider->property("valueVisible").toBool(), true);

        // SettingsSlider renders its own Label and must turn off the style readout.
        QQuickItem* const settingsSlider = findByObjectName(item, QStringLiteral("settingsSlider"));
        QVERIFY(settingsSlider);
        auto* const innerSlider = settingsSlider->property("slider").value<QQuickItem*>();
        QVERIFY(innerSlider);
        QVERIFY(innerSlider->property("valueVisible").isValid());
        QCOMPARE(innerSlider->property("valueVisible").toBool(), false);
    }

    void smallTextOverridesStylePixelSizeWithoutWarning()
    {
        QQmlEngine engine;
        engine.addImportPath(m_styleImportRoot);
        QQmlComponent component(&engine);
        component.setData(kSmallTextWindowQml, QUrl(QStringLiteral("qrc:/test/StyleCompatPixelFonts.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window);

        QQuickItem* const body = findByObjectName(window->contentItem(), QStringLiteral("bodyLabel"));
        QQuickItem* const row = findByObjectName(window->contentItem(), QStringLiteral("row"));
        QVERIFY(body && row);
        QQuickItem* const title = findByText(row, QStringLiteral("Row title"));
        QQuickItem* const description = findByText(row, QStringLiteral("Row description"));
        QQuickItem* const caption = findByObjectName(window->contentItem(), QStringLiteral("module-extension-caption"));
        QVERIFY(title && description && caption);

        // Confirm the fixture style presets pixelSize on body labels.
        const QFont bodyFont = body->property("font").value<QFont>();
        const QFont titleFont = title->property("font").value<QFont>();
        QCOMPARE(bodyFont.family(), QStringLiteral("Style Family"));
        QCOMPARE(bodyFont.pixelSize(), 24);
        QCOMPARE(titleFont.pixelSize(), 24);

        const int expectedSmall = window->property("expectedSmallPixelSize").toInt();
        QVERIFY(expectedSmall > 0);
        QVERIFY2(expectedSmall < bodyFont.pixelSize(),
                 qPrintable(
                     QStringLiteral("expected small size %1 < body %2").arg(expectedSmall).arg(bodyFont.pixelSize())));

        for (const QQuickItem* const text : {description, caption}) {
            const QFont font = text->property("font").value<QFont>();
            QCOMPARE(font.family(), QStringLiteral("Style Family"));
            QCOMPARE(font.weight(), QFont::Medium);
            QCOMPARE(font.italic(), true);
            QCOMPARE(font.pixelSize(), expectedSmall);
            QCOMPARE(font.pointSizeF(), -1.0);
            QVERIFY(font.pixelSize() < bodyFont.pixelSize());
        }
    }

    void smallTextOverridesStylePointSizeWithoutWarning()
    {
        QProcess child;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("PHOSPHOR_STYLE_COMPAT_MODE"), QStringLiteral("point"));
        child.setProcessEnvironment(env);
        child.start(QCoreApplication::applicationFilePath(), {});
        QVERIFY2(child.waitForStarted(10000), qPrintable(child.errorString()));
        QVERIFY2(child.waitForFinished(30000), "PointStyle child process timed out");
        const QByteArray output = child.readAllStandardOutput() + child.readAllStandardError();
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
    }

private:
    QString m_styleImportRoot;
};

class TestPointStyleCompat : public QObject
{
    Q_OBJECT

public:
    explicit TestPointStyleCompat(QString styleImportRoot)
        : m_styleImportRoot(std::move(styleImportRoot))
    {
    }

private Q_SLOTS:
    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Both point size and pixel size set")));
    }

    void smallTextOverridesStylePointSizeWithoutWarning()
    {
        QQmlEngine engine;
        engine.addImportPath(m_styleImportRoot);
        QQmlComponent component(&engine);
        component.setData(kSmallTextWindowQml, QUrl(QStringLiteral("qrc:/test/StyleCompatPointFonts.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window);

        QQuickItem* const body = findByObjectName(window->contentItem(), QStringLiteral("bodyLabel"));
        QQuickItem* const row = findByObjectName(window->contentItem(), QStringLiteral("row"));
        QVERIFY(body && row);
        QQuickItem* const title = findByText(row, QStringLiteral("Row title"));
        QQuickItem* const description = findByText(row, QStringLiteral("Row description"));
        QQuickItem* const caption = findByObjectName(window->contentItem(), QStringLiteral("module-extension-caption"));
        QVERIFY(title && description && caption);

        // Confirm the fixture style presets pointSize on body labels.
        const QFont bodyFont = body->property("font").value<QFont>();
        const QFont titleFont = title->property("font").value<QFont>();
        QCOMPARE(bodyFont.family(), QStringLiteral("Point Family"));
        QCOMPARE(bodyFont.pointSizeF(), 18.0);
        QCOMPARE(titleFont.pointSizeF(), 18.0);

        const int bodyPixelSize = window->property("bodyPixelSize").toInt();
        const int expectedSmall = window->property("expectedSmallPixelSize").toInt();
        QVERIFY(expectedSmall > 0);
        QVERIFY2(expectedSmall < bodyPixelSize,
                 qPrintable(QStringLiteral("expected small size %1 < body %2").arg(expectedSmall).arg(bodyPixelSize)));

        for (const QQuickItem* const text : {description, caption}) {
            const QFont font = text->property("font").value<QFont>();
            QCOMPARE(font.family(), QStringLiteral("Point Family"));
            QCOMPARE(font.weight(), QFont::Medium);
            QCOMPARE(font.italic(), true);
            QCOMPARE(font.pixelSize(), expectedSmall);
            QCOMPARE(font.pointSizeF(), -1.0);
            QVERIFY(font.pixelSize() < bodyPixelSize);
        }
    }

private:
    QString m_styleImportRoot;
};

int main(int argc, char** argv)
{
    QTemporaryDir styleRoot;
    if (!styleRoot.isValid()) {
        qFatal("Failed to create temporary style directory");
    }

    if (qgetenv("PHOSPHOR_STYLE_COMPAT_MODE") == "point") {
        if (!createPointStyle(styleRoot.path())) {
            qFatal("Failed to write PointStyle fixture files");
        }
        qputenv("QT_QUICK_CONTROLS_STYLE", "PointStyle");
        QGuiApplication app(argc, argv);
        TestPointStyleCompat test(styleRoot.path());
        return QTest::qExec(&test, argc, argv);
    }

    if (!createPixelStyle(styleRoot.path())) {
        qFatal("Failed to write PixelStyle fixture files");
    }
    qputenv("QT_QUICK_CONTROLS_STYLE", "PixelStyle");
    QGuiApplication app(argc, argv);
    TestStyleCompat test(styleRoot.path());
    return QTest::qExec(&test, argc, argv);
}

#include "test_style_compat.moc"
