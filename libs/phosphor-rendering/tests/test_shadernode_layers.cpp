// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Where a shader item draws: in the window, in a layer that it fills, and in
// a part of a layer. The scenes run on the Null backend of QRhi, so they need
// no display and no GPU. The test reads the rectangle that the node draws into.

#include <PhosphorRendering/ShaderEffect.h>
#include <PhosphorRendering/ShaderNodeRhi.h>

#include <QMatrix4x4>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QTest>

#include <rhi/qrhi.h>

#include <memory>

using PhosphorRendering::ShaderNodeRhi;

namespace {

constexpr QSize kWindow{200, 160};

/// A shader item that keeps where its node drew last.
class RecordingEffect : public PhosphorRendering::ShaderEffect
{
    Q_OBJECT

public:
    QRectF drawn;
    PhosphorRendering::DrawViewport viewport;
    QSize target;

protected:
    ShaderNodeRhi* createShaderNode() override
    {
        class Node : public ShaderNodeRhi
        {
        public:
            explicit Node(RecordingEffect* effect)
                : ShaderNodeRhi(effect)
                , m_effect(effect)
            {
            }

            void render(const RenderState* state) override
            {
                m_effect->drawn = drawRect();
                m_effect->target = renderTarget()->pixelSize();
                ShaderNodeRhi::render(state);
            }

        protected:
            void draw(const PhosphorRendering::DrawViewport& viewport) override
            {
                m_effect->viewport = viewport;
                ShaderNodeRhi::draw(viewport);
            }

        private:
            RecordingEffect* m_effect;
        };
        return new Node(this);
    }
};

/// One scene with its own QML engine and RHI.
class Scene
{
public:
    explicit Scene(const QByteArray& qml)
    {
        m_window = std::make_unique<QQuickWindow>(&m_control);
        m_window->resize(kWindow);
        m_window->contentItem()->setSize(kWindow);
        ratio = m_window->effectiveDevicePixelRatio();
        if (!m_control.initialize()) {
            error = QStringLiteral("the render control did not start");
            return;
        }
        QRhi* const rhi = m_control.rhi();
        const QSize pixels = (QSizeF(kWindow) * ratio).toSize();
        m_texture.reset(rhi->newTexture(QRhiTexture::RGBA8, pixels, 1, QRhiTexture::RenderTarget));
        m_depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, pixels));
        if (!m_texture->create() || !m_depth->create()) {
            error = QStringLiteral("no texture");
            return;
        }
        QRhiTextureRenderTargetDescription description{QRhiColorAttachment(m_texture.get())};
        description.setDepthStencilBuffer(m_depth.get());
        m_target.reset(rhi->newTextureRenderTarget(description));
        m_pass.reset(m_target->newCompatibleRenderPassDescriptor());
        m_target->setRenderPassDescriptor(m_pass.get());
        if (!m_target->create()) {
            error = QStringLiteral("no render target");
            return;
        }
        QQuickRenderTarget target = QQuickRenderTarget::fromRhiRenderTarget(m_target.get());
        target.setDevicePixelRatio(ratio);
        m_window->setRenderTarget(target);

        QQmlComponent component(&m_engine);
        component.setData("import QtQuick\nimport TestShaders as P\nItem { width: 200; height: 160\n" + qml + "\n}",
                          {});
        m_root.reset(qobject_cast<QQuickItem*>(component.create()));
        effect = m_root ? m_root->findChild<RecordingEffect*>() : nullptr;
        if (!effect) {
            error = QStringLiteral("no shader item: ") + component.errorString();
            return;
        }
        m_root->setParentItem(m_window->contentItem());
    }

    ~Scene()
    {
        m_root.reset();
        m_window.reset();
        m_target.reset();
        m_pass.reset();
        m_depth.reset();
        m_texture.reset();
    }

    void sync()
    {
        m_control.polishItems();
        m_control.beginFrame();
        m_control.sync();
    }

    void render()
    {
        m_control.render();
        m_control.endFrame();
    }

    RecordingEffect* effect = nullptr;
    qreal ratio = 0;
    QString error;

private:
    QQmlEngine m_engine;
    QQuickRenderControl m_control;
    std::unique_ptr<QRhiTexture> m_texture;
    std::unique_ptr<QRhiRenderBuffer> m_depth;
    std::unique_ptr<QRhiRenderPassDescriptor> m_pass;
    std::unique_ptr<QRhiTextureRenderTarget> m_target;
    std::unique_ptr<QQuickWindow> m_window;
    std::unique_ptr<QQuickItem> m_root;
};

bool isNear(const QRectF& a, const QRectF& b)
{
    constexpr qreal kTolerance = 0.02;
    return qAbs(a.left() - b.left()) < kTolerance && qAbs(a.top() - b.top()) < kTolerance
        && qAbs(a.right() - b.right()) < kTolerance && qAbs(a.bottom() - b.bottom()) < kTolerance;
}

QString difference(const QRectF& actual, const QRectF& expected)
{
    const auto text = [](const QRectF& rect) {
        return QStringLiteral("%1,%2 %3x%4").arg(rect.x()).arg(rect.y()).arg(rect.width()).arg(rect.height());
    };
    return QStringLiteral("drawn at %1, expected %2").arg(text(actual), text(expected));
}

} // namespace

class TestShaderNodeLayers : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Null);
        qmlRegisterType<RecordingEffect>("TestShaders", 1, 0, "ShaderEffect");
        // The second run of this test sets the ratio. It must reach the window.
        QCOMPARE(QQuickWindow().effectiveDevicePixelRatio(), qgetenv("QT_SCALE_FACTOR").toDouble());
    }

    /// The rectangle of each item in its target, which is the window or the
    /// innermost layer. The Null backend stores the first line of a layer at the
    /// top, as Vulkan does. rectInTarget() has the case of OpenGL.
    void itemDrawsWhereItIs_data()
    {
        QTest::addColumn<QByteArray>("qml");
        QTest::addColumn<QSizeF>("layer");
        QTest::addColumn<QRectF>("expected");

        const QSizeF window;
        QTest::newRow("no layer") << QByteArray("P.ShaderEffect { x: 40; y: 20; width: 60; height: 40 }") << window
                                  << QRectF(40, 20, 60, 40);
        QTest::newRow("no layer, scaled item") << QByteArray(
            "P.ShaderEffect { x: 40; y: 20; width: 60; height: 40; scale: 0.5; transformOrigin: Item.TopLeft }")
                                               << window << QRectF(40, 20, 30, 20);
        QTest::newRow("inside a clip") << QByteArray(
            "Item { x: 30; y: 10; width: 120; height: 100; clip: true\n"
            "P.ShaderEffect { x: 20; y: 50; width: 40; height: 30 } }")
                                       << window << QRectF(50, 60, 40, 30);
        QTest::newRow("fills a layer") << QByteArray(
            "Item { x: 40; y: 20; width: 60; height: 40; layer.enabled: true\n"
            "P.ShaderEffect { anchors.fill: parent } }")
                                       << QSizeF(60, 40) << QRectF(0, 0, 60, 40);
        QTest::newRow("fills a scaled layer") << QByteArray(
            "Item { x: 40; y: 20; width: 60; height: 40; scale: 0.5; layer.enabled: true\n"
            "P.ShaderEffect { anchors.fill: parent } }")
                                              << QSizeF(60, 40) << QRectF(0, 0, 60, 40);
        QTest::newRow("part of a layer") << QByteArray(
            "Item { x: 30; y: 10; width: 120; height: 100; layer.enabled: true\n"
            "P.ShaderEffect { x: 20; y: 50; width: 40; height: 30 } }")
                                         << QSizeF(120, 100) << QRectF(20, 50, 40, 30);
        QTest::newRow("part of a scaled layer") << QByteArray(
            "Item { x: 30; y: 10; width: 120; height: 100; scale: 0.5; layer.enabled: true\n"
            "P.ShaderEffect { x: 20; y: 50; width: 40; height: 30 } }")
                                                << QSizeF(120, 100) << QRectF(20, 50, 40, 30);
        QTest::newRow("part of a layer in a layer") << QByteArray(
            "Item { x: 10; y: 5; width: 160; height: 140; layer.enabled: true\n"
            "Item { x: 20; y: 5; width: 120; height: 100; layer.enabled: true\n"
            "P.ShaderEffect { x: 20; y: 50; width: 40; height: 30 } } }")
                                                    << QSizeF(120, 100) << QRectF(20, 50, 40, 30);
        QTest::newRow("over the edge of a layer") << QByteArray(
            "Item { x: 30; y: 10; width: 120; height: 100; layer.enabled: true\n"
            "P.ShaderEffect { x: -20; y: 80; width: 60; height: 60 } }")
                                                  << QSizeF(120, 100) << QRectF(-20, 80, 60, 60);
    }

    void itemDrawsWhereItIs()
    {
        QFETCH(QByteArray, qml);
        QFETCH(QSizeF, layer);
        QFETCH(QRectF, expected);

        Scene scene(qml);
        QVERIFY2(scene.error.isEmpty(), qPrintable(scene.error));
        scene.sync();
        scene.render();

        const QSizeF target = layer.isEmpty() ? QSizeF(kWindow) : layer;
        QCOMPARE(scene.effect->target, (target * scene.ratio).toSize());
        const QRectF want(expected.topLeft() * scene.ratio, expected.size() * scene.ratio);
        QVERIFY2(isNear(scene.effect->drawn, want), qPrintable(difference(scene.effect->drawn, want)));
    }

    /// The scissor is the part of the item that the clips of its parents show.
    void itemStaysInsideTheClip_data()
    {
        QTest::addColumn<QByteArray>("qml");
        QTest::addColumn<QSize>("layer");
        QTest::addColumn<QRect>("item");
        QTest::addColumn<QRect>("shown");

        const QSize window = kWindow;
        QTest::newRow("no clip") << QByteArray("P.ShaderEffect { x: 40; y: 20; width: 60; height: 40 }") << window
                                 << QRect(40, 20, 60, 40) << QRect(40, 20, 60, 40);
        QTest::newRow("over the end of a clip") << QByteArray(
            "Item { x: 32; y: 12; width: 120; height: 100; clip: true\n"
            "P.ShaderEffect { x: 20; y: 80; width: 40; height: 60 } }")
                                                << window << QRect(52, 92, 40, 60) << QRect(52, 92, 40, 20);
        QTest::newRow("over the start of a clip") << QByteArray(
            "Item { x: 32; y: 12; width: 120; height: 100; clip: true\n"
            "P.ShaderEffect { x: -20; y: -8; width: 40; height: 60 } }")
                                                  << window << QRect(12, 4, 40, 60) << QRect(32, 12, 20, 52);
        QTest::newRow("outside a clip") << QByteArray(
            "Item { x: 32; y: 12; width: 120; height: 60; clip: true\n"
            "P.ShaderEffect { x: 20; y: 80; width: 40; height: 40 } }")
                                        << window << QRect(52, 92, 40, 40) << QRect();
        QTest::newRow("two clips") << QByteArray(
            "Item { x: 32; y: 12; width: 120; height: 100; clip: true\n"
            "Item { x: 20; y: 40; width: 120; height: 100; clip: true\n"
            "P.ShaderEffect { x: -8; y: 20; width: 40; height: 60 } } }")
                                   << window << QRect(44, 72, 40, 60) << QRect(52, 72, 32, 40);
        QTest::newRow("a clip in a layer") << QByteArray(
            "Item { x: 8; y: 4; width: 160; height: 140; layer.enabled: true\n"
            "Item { x: 20; y: 4; width: 120; height: 100; clip: true\n"
            "P.ShaderEffect { x: 20; y: 80; width: 40; height: 60 } } }")
                                           << QSize(160, 140) << QRect(40, 84, 40, 60) << QRect(40, 84, 40, 20);
    }

    void itemStaysInsideTheClip()
    {
        QFETCH(QByteArray, qml);
        QFETCH(QSize, layer);
        QFETCH(QRect, item);
        QFETCH(QRect, shown);

        Scene scene(qml);
        QVERIFY2(scene.error.isEmpty(), qPrintable(scene.error));
        scene.sync();
        scene.render();

        // Each position is a multiple of 4, so it is a full pixel at the ratio 1.25 too. Framebuffer y points up.
        const auto toFramebuffer = [height = layer.height(), ratio = scene.ratio](const QRect& rect) {
            return QRectF(QPointF(rect.x(), height - rect.y() - rect.height()) * ratio, QSizeF(rect.size()) * ratio)
                .toRect();
        };
        QCOMPARE(scene.effect->viewport.viewport, toFramebuffer(item));
        if (shown.isEmpty()) {
            QVERIFY(scene.effect->viewport.scissor.isEmpty());
        } else {
            QCOMPARE(scene.effect->viewport.scissor, toFramebuffer(shown));
        }
    }

    /// The application thread can resize the item while the render thread draws.
    void nodeDrawsTheSizeOfTheSync()
    {
        Scene scene("P.ShaderEffect { x: 40; y: 20; width: 60; height: 40 }");
        QVERIFY2(scene.error.isEmpty(), qPrintable(scene.error));
        scene.sync();
        scene.effect->setSize(QSizeF(10, 10));
        scene.render();
        QCOMPARE(scene.effect->drawn.size(), QSizeF(60, 40) * scene.ratio);

        scene.sync();
        scene.render();
        QCOMPARE(scene.effect->drawn.size(), QSizeF(10, 10) * scene.ratio);
    }

    /// The projections that Qt Quick makes for each kind of target.
    void rectInTarget_data()
    {
        QTest::addColumn<QMatrix4x4>("projection");
        QTest::addColumn<bool>("yUpInNdc");
        QTest::addColumn<QRectF>("expected");

        const auto ortho = [](float bottom, float top) {
            QMatrix4x4 matrix;
            matrix.ortho(0, 200, bottom, top, 1, -1);
            return matrix;
        };
        const QRectF fromTop(40, 20, 60, 40);
        // OpenGL stores a layer with its first line at the bottom.
        const QRectF fromBottom(40, 160 - 20 - 40, 60, 40);
        QTest::newRow("OpenGL window, or layer with no mirroring") << ortho(160, 0) << true << fromTop;
        QTest::newRow("OpenGL layer") << ortho(0, 160) << true << fromBottom;
        QTest::newRow("Vulkan window or layer") << ortho(0, 160) << false << fromTop;
    }

    void rectInTarget()
    {
        QFETCH(QMatrix4x4, projection);
        QFETCH(bool, yUpInNdc);
        QFETCH(QRectF, expected);

        QMatrix4x4 item;
        item.translate(40, 20);
        for (const int ratio : {1, 2}) {
            const QRectF rect =
                ShaderNodeRhi::rectInTarget(projection * item, QSizeF(60, 40), kWindow * ratio, yUpInNdc);
            const QRectF want(expected.topLeft() * ratio, expected.size() * ratio);
            QVERIFY2(isNear(rect, want), qPrintable(difference(rect, want)));
        }
    }

    /// The matrices hold floats. An edge at half a pixel rounds up as the
    /// exact position does, at each position of the item.
    void halfPixelEdgesRoundUp_data()
    {
        QTest::addColumn<int>("logical");
        QTest::addColumn<qreal>("ratio");
        QTest::newRow("960 at 1.5") << 960 << 1.5;
        QTest::newRow("1536 at 1.25") << 1536 << 1.25;
        QTest::newRow("3072 at 1.25") << 3072 << 1.25;
        QTest::newRow("5120 at 1.5") << 5120 << 1.5;
    }

    void halfPixelEdgesRoundUp()
    {
        QFETCH(int, logical);
        QFETCH(qreal, ratio);

        const QSize target = QSize(logical, logical) * ratio;
        for (const bool yUpInNdc : {true, false}) {
            QMatrix4x4 projection;
            projection.ortho(0, logical, yUpInNdc ? logical : 0, yUpInNdc ? 0 : logical, 1, -1);
            for (int position = 0; position + 41 <= logical; ++position) {
                QMatrix4x4 item;
                item.translate(position, position);
                const QRectF rect = ShaderNodeRhi::rectInTarget(projection * item, QSizeF(40, 41), target, yUpInNdc);
                QCOMPARE(qRound(rect.left()), qRound(position * ratio));
                QCOMPARE(qRound(rect.top()), qRound(position * ratio));
                QCOMPARE(qRound(rect.right()), qRound((position + 40) * ratio));
                QCOMPARE(qRound(rect.bottom()), qRound((position + 41) * ratio));
            }
        }
    }
};

QTEST_MAIN(TestShaderNodeLayers)

#include "test_shadernode_layers.moc"
