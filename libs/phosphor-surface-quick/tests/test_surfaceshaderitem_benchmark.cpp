// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurfaceQuick/SurfaceShaderItem.h>

#include <PhosphorSurface/SurfacePackLocation.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPointF>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QRectF>
#include <QSGNode>
#include <QScopeGuard>
#include <QSizeF>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <cstdint>
#include <memory>

using PhosphorSurfaceQuick::SurfaceShaderItem;

class SurfaceShaderItemProbe : public SurfaceShaderItem
{
public:
    using SurfaceShaderItem::SurfaceShaderItem;

    QSGNode* driveUpdatePaintNode(QSGNode* oldNode)
    {
        return updatePaintNode(oldNode, nullptr);
    }
};

namespace {

bool writeTextFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return file.write(content) == content.size();
}

const QByteArray kMinimalVert = QByteArrayLiteral(
    "#version 450\n"
    "layout(location = 0) in vec4 qt_Vertex;\n"
    "layout(location = 1) in vec2 qt_MultiTexCoord0;\n"
    "layout(location = 0) out vec2 vTexCoord;\n"
    "void main() {\n"
    "    vTexCoord = qt_MultiTexCoord0;\n"
    "    gl_Position = qt_Vertex;\n"
    "}\n");

const QByteArray kMinimalFrag = QByteArrayLiteral(
    "#version 450\n"
    "layout(location = 0) in vec2 vTexCoord;\n"
    "layout(location = 0) out vec4 fragColor;\n"
    "void main() {\n"
    "    fragColor = vec4(vTexCoord, 0.0, 1.0);\n"
    "}\n");

} // namespace

class SurfaceShaderItemBenchmarkTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void updatePaintNodeSteadyStateNoBackdropBurst()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
        const QString packDir = tempDir.filePath(QStringLiteral("glow"));
        QVERIFY(QDir().mkpath(sharedDir));
        QVERIFY(QDir().mkpath(packDir));
        const QString vertPath = sharedDir + QStringLiteral("/surface.vert");
        const QString fragPath = packDir + QStringLiteral("/effect.frag");
        QVERIFY(writeTextFile(vertPath, kMinimalVert));
        QVERIFY(writeTextFile(fragPath, kMinimalFrag));

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(400.0, 300.0));
        item.setSurfaceScale(2.0);
        item.setSurfaceFocused(true);
        item.setSurfaceSize(QSizeF(800.0, 600.0));
        item.setSurfaceFrameTopLeft(QPointF(8.0, 8.0));
        item.setSurfaceFrameSize(QSizeF(784.0, 584.0));
        item.setShaderIncludePaths({sharedDir, tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(fragPath));

        QSGNode* node = item.driveUpdatePaintNode(nullptr);
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);

        uint64_t syncCount = 0;
        QBENCHMARK {
            uint64_t iterCount = 0;
            for (int i = 0; i < 10000; ++i) {
                node = item.driveUpdatePaintNode(node);
                iterCount += node != nullptr ? 1u : 0u;
            }
            syncCount = iterCount;
        }
        QCOMPARE(syncCount, uint64_t(10000));
    }

    void updatePaintNodeSteadyStateWithBackdropBurst()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
        const QString packDir = tempDir.filePath(QStringLiteral("blur"));
        QVERIFY(QDir().mkpath(sharedDir));
        QVERIFY(QDir().mkpath(packDir));
        const QString vertPath = sharedDir + QStringLiteral("/surface.vert");
        const QString fragPath = packDir + QStringLiteral("/effect.frag");
        QVERIFY(writeTextFile(vertPath, kMinimalVert));
        QVERIFY(writeTextFile(fragPath, kMinimalFrag));

        QImage wallpaper(1920, 1080, QImage::Format_RGBA8888);
        wallpaper.fill(Qt::darkBlue);

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(400.0, 300.0));
        item.setUseWallpaper(true);
        item.setWallpaperTexture(wallpaper);
        item.setBackdropScreenRect(QRectF(0.0, 0.0, 1920.0, 1080.0));
        item.setBackdropSurfaceRect(QRectF(100.0, 50.0, 400.0, 300.0));
        item.setShaderIncludePaths({sharedDir, tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(fragPath));

        QSGNode* node = item.driveUpdatePaintNode(nullptr);
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);

        uint64_t syncCount = 0;
        QBENCHMARK {
            uint64_t iterCount = 0;
            for (int i = 0; i < 10000; ++i) {
                node = item.driveUpdatePaintNode(node);
                iterCount += node != nullptr ? 1u : 0u;
            }
            syncCount = iterCount;
        }
        QCOMPARE(syncCount, uint64_t(10000));
    }

    void updatePaintNodeReloadBurst()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString emptyA = tempDir.filePath(QStringLiteral("emptyA"));
        const QString emptyB = tempDir.filePath(QStringLiteral("emptyB"));
        const QString emptyC = tempDir.filePath(QStringLiteral("emptyC"));
        const QString sharedDir = tempDir.filePath(QStringLiteral("shared"));
        const QString packDir = tempDir.filePath(QStringLiteral("border"));
        QVERIFY(QDir().mkpath(emptyA));
        QVERIFY(QDir().mkpath(emptyB));
        QVERIFY(QDir().mkpath(emptyC));
        QVERIFY(QDir().mkpath(sharedDir));
        QVERIFY(QDir().mkpath(packDir));
        const QString vertPath = sharedDir + QStringLiteral("/surface.vert");
        const QString fragPath = packDir + QStringLiteral("/effect.frag");
        QVERIFY(writeTextFile(vertPath, kMinimalVert));
        QVERIFY(writeTextFile(fragPath, kMinimalFrag));

        SurfaceShaderItemProbe item;
        item.setSize(QSizeF(400.0, 300.0));
        item.setShaderIncludePaths({emptyA, emptyB, emptyC, sharedDir, tempDir.path()});
        item.setShaderSource(QUrl::fromLocalFile(fragPath));

        QSGNode* node = item.driveUpdatePaintNode(nullptr);
        auto cleanup = qScopeGuard([&]() {
            if (node != nullptr) {
                item.setSize(QSizeF(0.0, 0.0));
                node = item.driveUpdatePaintNode(node);
            }
        });
        QVERIFY(node != nullptr);
        QCOMPARE(item.status(), SurfaceShaderItem::Status::Ready);

        uint64_t readyCount = 0;
        QBENCHMARK {
            uint64_t iterCount = 0;
            for (int i = 0; i < 200; ++i) {
                item.reloadShader();
                node = item.driveUpdatePaintNode(node);
                iterCount += item.status() == SurfaceShaderItem::Status::Ready ? 1u : 0u;
            }
            readyCount = iterCount;
        }
        QCOMPARE(readyCount, uint64_t(200));
    }

    void surfaceIncludePathsBurst()
    {
        const QString subdir = QStringLiteral("phosphor-bench/surface");
        const QString root =
            QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QLatin1Char('/') + subdir;
        QVERIFY(QDir().mkpath(root + QStringLiteral("/shared")));

        PhosphorSurfaceShaders::setSurfacePackDataSubdir(subdir);
        auto cleanup = qScopeGuard([&]() {
            PhosphorSurfaceShaders::setSurfacePackDataSubdir(QString());
            QDir(QFileInfo(root).absolutePath()).removeRecursively();
        });

        uint64_t count = 0;
        QBENCHMARK {
            uint64_t iterCount = 0;
            for (int i = 0; i < 500; ++i) {
                iterCount += static_cast<uint64_t>(SurfaceShaderItem::surfaceIncludePaths().size());
            }
            count = iterCount;
        }
        QVERIFY(count >= uint64_t(1000));
    }

    void surfaceStateSettersBurst()
    {
        SurfaceShaderItem item;
        const QSizeF sizeA(800.0, 600.0);
        const QSizeF sizeB(1024.0, 768.0);
        const QPointF tlA(8.0, 8.0);
        const QPointF tlB(16.0, 16.0);
        const QRectF screenRect(0.0, 0.0, 1920.0, 1080.0);
        const QRectF surfA(100.0, 50.0, 400.0, 300.0);
        const QRectF surfB(120.0, 60.0, 420.0, 320.0);

        uint64_t focusedCount = 0;
        QBENCHMARK {
            uint64_t iterFocused = 0;
            for (int i = 0; i < 5000; ++i) {
                const bool odd = (i & 1) != 0;
                item.setSurfaceOpacity(odd ? 0.8 : 1.0);
                item.setSurfaceScale(odd ? 1.5 : 2.0);
                item.setSurfaceFocused(odd);
                item.setSurfaceSize(odd ? sizeA : sizeB);
                item.setSurfaceFrameTopLeft(odd ? tlA : tlB);
                item.setSurfaceFrameSize(odd ? sizeA : sizeB);
                item.setBackdropScreenRect(screenRect);
                item.setBackdropSurfaceRect(odd ? surfA : surfB);
                // Idempotent repeat checks the fast no-op path.
                item.setSurfaceOpacity(odd ? 0.8 : 1.0);
                item.setSurfaceFocused(odd);
                item.setBackdropScreenRect(screenRect);
                iterFocused += item.surfaceFocused() ? 1u : 0u;
            }
            focusedCount = iterFocused;
        }
        QCOMPARE(focusedCount, uint64_t(2500));
    }

    void decorationAnchorResolveBurst()
    {
        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(QByteArrayLiteral(
                         "import QtQuick\nimport org.phosphor.surface\n"
                         "Item {\n"
                         "    width: 300; height: 200\n"
                         "    property alias deco: deco\n"
                         "    property alias treeA: treeA\n"
                         "    property alias treeB: treeB\n"
                         "    Item {\n"
                         "        id: treeA\n"
                         "        Item { Item {} Item {} Item {} }\n"
                         "        Item { Item {} Item { Item {} Item {} } }\n"
                         "        Item {\n"
                         "            Item {}\n"
                         "            Item { Item { width: 100; height: 50; property bool shaderAnchor: true } }\n"
                         "        }\n"
                         "    }\n"
                         "    Item {\n"
                         "        id: treeB\n"
                         "        Item { Item {} Item {} }\n"
                         "        Item { Item { Item { width: 120; height: 60; objectName: \"shaderAnchor\" } } }\n"
                         "    }\n"
                         "    SurfaceDecoration {\n"
                         "        id: deco\n"
                         "        anchors.fill: parent\n"
                         "        decorationChain: []\n"
                         "        contentItem: treeA\n"
                         "    }\n"
                         "}\n"),
                     QUrl(QStringLiteral("inline://SurfaceDecorationAnchorBench.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(comp.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> root(comp.create());
        QVERIFY(root != nullptr);

        auto* deco = root->property("deco").value<QQuickItem*>();
        auto* treeA = root->property("treeA").value<QQuickItem*>();
        auto* treeB = root->property("treeB").value<QQuickItem*>();
        QVERIFY(deco != nullptr);
        QVERIFY(treeA != nullptr);
        QVERIFY(treeB != nullptr);

        uint64_t resolvedCount = 0;
        QBENCHMARK {
            uint64_t iterCount = 0;
            for (int i = 0; i < 200; ++i) {
                deco->setProperty("contentItem", QVariant::fromValue((i & 1) != 0 ? treeA : treeB));
                iterCount += deco->property("shaderAnchorItem").value<QQuickItem*>() != nullptr ? 1u : 0u;
            }
            resolvedCount = iterCount;
        }
        QCOMPARE(resolvedCount, uint64_t(200));
    }
};

QTEST_MAIN(SurfaceShaderItemBenchmarkTest)
#include "test_surfaceshaderitem_benchmark.moc"
