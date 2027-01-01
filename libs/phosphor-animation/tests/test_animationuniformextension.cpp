// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Pins the std140 layout of AnimationUniformExtension — the trailing UBO
// region animation shaders read as iSurfaceScreenPos / iAnchorSize /
// iAnchorPosInFbo / iAnchorRectInTexture. The GLSL UBO declaration in
// data/animations/shared/animation_uniforms.glsl hard-codes those
// offsets (672 / 688 / 696 / 704); any drift between the C++ struct and
// the GLSL block makes every animation shader read garbage. The
// extension is render-thread write-only and has no getters by design,
// so the test inspects the byte image write() produces.

#include <PhosphorAnimation/AnimationShaderContract.h>
#include <PhosphorAnimation/AnimationUniformExtension.h>
#include <PhosphorShaders/BaseUniforms.h>

#include <QPointF>
#include <QSizeF>
#include <QTest>
#include <QVector2D>
#include <QVector4D>

#include <array>
#include <cstring>
#include <limits>

using PhosphorAnimation::AnimationUniformExtension;

namespace {
/// Pull one float out of the write() byte image at a byte offset.
float floatAt(const std::array<char, 848>& buf, int byteOffset)
{
    float v = 0.0f;
    std::memcpy(&v, buf.data() + byteOffset, sizeof(float));
    return v;
}

/// Same, for the tail's int fields (iHasOldWindow, iHasSurfaceLayer, iOutputLinearColor).
int intAt(const std::array<char, 848>& buf, int byteOffset)
{
    int v = 0;
    std::memcpy(&v, buf.data() + byteOffset, sizeof(int));
    return v;
}
} // namespace

class TestAnimationUniformExtension : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    // The extension appends exactly 848 bytes after BaseUniforms (anchor
    // fields, the transition-class tail, the icon rect, the two 16-slot
    // move arrays at std140 vec2 stride 16, the 32-byte compositor
    // surface-layer + color-space tail, the old-content anchor, the output
    // primaries and the covers), landing the animation UBO total at 1520.
    // animation_uniforms.glsl's UBO branch declares the matching
    // trailing fields — a mismatch desyncs every animation shader's UBO
    // upload.
    void testExtensionSizeAndUboTotal()
    {
        AnimationUniformExtension ext;
        QCOMPARE(ext.extensionSize(), 848);
        QCOMPARE(ext.extensionSize(), AnimationUniformExtension::kExtensionBytes);
        QCOMPARE(static_cast<int>(sizeof(PhosphorShaders::BaseUniforms)) + ext.extensionSize(), 1520);
    }

    // A freshly constructed extension carries the (0, 0, 1, 1) identity in
    // iAnchorRectInTexture and iLayerRectInTexture, plus 1.0f iWindowOpacity
    // and 0 for iHasSurfaceLayer / iOutputLinearColor, so surfaceColor() and
    // animation.vert stay passthrough before the host's first geometry sync.
    void testDefaultAnchorRectIsIdentity()
    {
        AnimationUniformExtension ext;
        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);
        QCOMPARE(floatAt(buf, 32), 0.0f); // iAnchorRectInTexture.x
        QCOMPARE(floatAt(buf, 36), 0.0f); // iAnchorRectInTexture.y
        QCOMPARE(floatAt(buf, 40), 1.0f); // iAnchorRectInTexture.z
        QCOMPARE(floatAt(buf, 44), 1.0f); // iAnchorRectInTexture.w
        QCOMPARE(floatAt(buf, 672), 0.0f); // iLayerRectInTexture.x
        QCOMPARE(floatAt(buf, 676), 0.0f); // iLayerRectInTexture.y
        QCOMPARE(floatAt(buf, 680), 1.0f); // iLayerRectInTexture.z
        QCOMPARE(floatAt(buf, 684), 1.0f); // iLayerRectInTexture.w
        QCOMPARE(floatAt(buf, 688), 1.0f); // iWindowOpacity
        QCOMPARE(intAt(buf, 692), 0); // iHasSurfaceLayer
        QCOMPARE(intAt(buf, 696), 0); // iOutputLinearColor
        // iOldAnchorRectInTexture is zero: oldColor() then uses iAnchorRectInTexture.
        for (int offset = 704; offset < 720; offset += 4) {
            QCOMPARE(floatAt(buf, offset), 0.0f);
        }
    }

    // The old-content anchor lands at extension offset 704 (UBO 1376), the
    // offset that animation_uniforms.glsl's UBO branch declares, and leaves
    // the live anchor alone.
    void testOldAnchorRectOffset()
    {
        AnimationUniformExtension ext;
        ext.setIAnchorRectInTexture(QVector4D(0.1f, 0.2f, 0.5f, 0.625f));
        ext.clearDirty();
        ext.setIOldAnchorRectInTexture(QVector4D(0.25f, 0.125f, 0.5f, 0.75f));
        QVERIFY(ext.isDirty());
        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);
        QCOMPARE(floatAt(buf, 704), 0.25f);
        QCOMPARE(floatAt(buf, 708), 0.125f);
        QCOMPARE(floatAt(buf, 712), 0.5f);
        QCOMPARE(floatAt(buf, 716), 0.75f);
        QCOMPARE(floatAt(buf, 32), 0.1f);
        QCOMPARE(floatAt(buf, 44), 0.625f);
        ext.clearDirty();
        ext.setIOldAnchorRectInTexture(QVector4D(0.25f, 0.125f, 0.5f, 0.75f));
        QVERIFY(!ext.isDirty());
    }

    // Every setter lands its value at the std140 offset
    // animation_uniforms.glsl's UBO branch declares, expressed here
    // relative to the extension's start (UBO offset minus
    // sizeof(BaseUniforms)):
    //   iSurfaceScreenPos    @ 0  (UBO 672)
    //   iAnchorSize          @ 16 (UBO 688)
    //   iAnchorPosInFbo      @ 24 (UBO 696)
    //   iAnchorRectInTexture @ 32 (UBO 704)
    void testSettersWriteAtDeclaredOffsets()
    {
        AnimationUniformExtension ext;
        ext.setISurfaceScreenPos(QVector4D(11.0f, 22.0f, 33.0f, 44.0f));
        ext.setIAnchorSize(QSizeF(55.0, 66.0));
        ext.setIAnchorPosInFbo(QPointF(77.0, 88.0));
        ext.setIAnchorRectInTexture(QVector4D(0.1f, 0.2f, 0.5f, 0.625f));

        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);

        QCOMPARE(floatAt(buf, 0), 11.0f);
        QCOMPARE(floatAt(buf, 4), 22.0f);
        QCOMPARE(floatAt(buf, 8), 33.0f);
        QCOMPARE(floatAt(buf, 12), 44.0f);

        QCOMPARE(floatAt(buf, 16), 55.0f);
        QCOMPARE(floatAt(buf, 20), 66.0f);

        QCOMPARE(floatAt(buf, 24), 77.0f);
        QCOMPARE(floatAt(buf, 28), 88.0f);

        QCOMPARE(floatAt(buf, 32), 0.1f);
        QCOMPARE(floatAt(buf, 36), 0.2f);
        QCOMPARE(floatAt(buf, 40), 0.5f);
        QCOMPARE(floatAt(buf, 44), 0.625f);
    }

    // The transition-class tail lands at the offsets the GLSL block
    // declares, relative to the extension's start:
    //   iSwitchDelta      @ 48  (UBO 720)
    //   iStripMotion      @ 64  (UBO 736)
    //   iStripRect        @ 80  (UBO 752)
    //   iFromRect         @ 96  (UBO 768)
    //   iToRect           @ 112 (UBO 784)
    //   iStripAxis        @ 128 (UBO 800)
    //   iOldWindowOpacity @ 136 (UBO 808)
    //   iHasOldWindow     @ 140 (UBO 812) — the tail's one int; a
    //                       float/int swap or reorder there passes every
    //                       float pin, so it gets its own check.
    void testTransitionTailOffsets()
    {
        AnimationUniformExtension ext;
        ext.setISwitchDelta(QVector4D(1.0f, 2.0f, 3.0f, 4.0f));
        ext.setIStripMotion(QVector4D(5.0f, 6.0f, 7.0f, 8.0f));
        ext.setIStripRect(QVector4D(9.0f, 10.0f, 11.0f, 12.0f));
        ext.setIFromRect(QVector4D(13.0f, 14.0f, 15.0f, 16.0f));
        ext.setIToRect(QVector4D(17.0f, 18.0f, 19.0f, 20.0f));
        ext.setIStripAxis(QVector2D(21.0f, 22.0f));
        ext.setIOldWindowOpacity(0.75f);
        ext.setIHasOldWindow(true);

        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);

        QCOMPARE(floatAt(buf, 48), 1.0f);
        QCOMPARE(floatAt(buf, 60), 4.0f);
        QCOMPARE(floatAt(buf, 64), 5.0f);
        QCOMPARE(floatAt(buf, 80), 9.0f);
        QCOMPARE(floatAt(buf, 96), 13.0f);
        QCOMPARE(floatAt(buf, 112), 17.0f);
        QCOMPARE(floatAt(buf, 128), 21.0f);
        QCOMPARE(floatAt(buf, 132), 22.0f);
        QCOMPARE(floatAt(buf, 136), 0.75f);
        QCOMPARE(intAt(buf, 140), 1);
    }

    // The icon rect and move arrays land at their declared offsets:
    //   iIconRect  @ 144 (UBO 816)
    //   iMoveTrail @ 160 (UBO 832), std140 vec2 stride 16
    //   iMoveMesh  @ 416 (UBO 1088), same stride
    void testIconRectAndMoveArrayOffsets()
    {
        AnimationUniformExtension ext;
        ext.setIIconRect(QVector4D(30.0f, 40.0f, 48.0f, 6.0f));
        ext.setIMoveTrail({QVector2D(1.5f, -2.5f), QVector2D(3.0f, -4.0f)});
        ext.setIMoveMesh({QVector2D(7.0f, 8.0f)});

        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);

        QCOMPARE(floatAt(buf, 144), 30.0f);
        QCOMPARE(floatAt(buf, 156), 6.0f);
        // trail[0] at 160, trail[1] one 16-byte stride later.
        QCOMPARE(floatAt(buf, 160), 1.5f);
        QCOMPARE(floatAt(buf, 164), -2.5f);
        QCOMPARE(floatAt(buf, 176), 3.0f);
        QCOMPARE(floatAt(buf, 180), -4.0f);
        // Unsupplied entries zero-fill.
        QCOMPARE(floatAt(buf, 192), 0.0f);
        QCOMPARE(floatAt(buf, 416), 7.0f);
        QCOMPARE(floatAt(buf, 420), 8.0f);
    }

    // The 32-byte compositor tail lands at the declared offsets:
    //   iLayerRectInTexture @ 672 (UBO 1344)
    //   iWindowOpacity      @ 688 (UBO 1360)
    //   iHasSurfaceLayer    @ 692 (UBO 1364)
    //   iOutputLinearColor  @ 696 (UBO 1368)
    void testSurfaceLayerAndLinearColorTailFields()
    {
        AnimationUniformExtension ext;
        ext.setILayerRectInTexture(QVector4D(0.05f, 0.1f, 0.8f, 0.75f));
        ext.setIWindowOpacity(0.625f);
        ext.setIHasSurfaceLayer(true);
        ext.setIOutputLinearColor(true);

        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);

        QCOMPARE(floatAt(buf, 672), 0.05f);
        QCOMPARE(floatAt(buf, 676), 0.1f);
        QCOMPARE(floatAt(buf, 680), 0.8f);
        QCOMPARE(floatAt(buf, 684), 0.75f);
        QCOMPARE(floatAt(buf, 688), 0.625f);
        QCOMPARE(intAt(buf, 692), 1);
        QCOMPARE(intAt(buf, 696), 1);
    }

    // The output color: iOutputPeak @ 700 (UBO 1372), iOutputColorMatrix @ 720 (UBO 1392).
    void testOutputColorFields()
    {
        AnimationUniformExtension ext;
        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);
        // An SDR output with sRGB colors is the default.
        QCOMPARE(floatAt(buf, 700), 1.0f);
        for (int i = 0; i < 12; ++i) {
            QCOMPARE(floatAt(buf, 720 + 4 * i), i % 5 == 0 ? 1.0f : 0.0f);
        }

        const std::array<float, 12> columns{1.0f, 2.0f, 3.0f, 0.0f, 4.0f, 5.0f, 6.0f, 0.0f, 7.0f, 8.0f, 9.0f, 0.0f};
        ext.clearDirty();
        ext.setIOutputPeak(4.5f);
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.setIOutputColorMatrix(columns);
        QVERIFY(ext.isDirty());
        ext.write(buf.data(), 0);
        QCOMPARE(floatAt(buf, 700), 4.5f);
        for (int i = 0; i < 12; ++i) {
            QCOMPARE(floatAt(buf, 720 + 4 * i), columns[static_cast<std::size_t>(i)]);
        }
        ext.clearDirty();
        ext.setIOutputPeak(4.5f);
        ext.setIOutputColorMatrix(columns);
        QVERIFY(!ext.isDirty());

        for (const float wrong : {0.5f, -1.0f, std::numeric_limits<float>::quiet_NaN()}) {
            ext.setIOutputPeak(wrong);
            ext.write(buf.data(), 0);
            QCOMPARE(floatAt(buf, 700), 1.0f);
        }
    }

    // The covers: iCoverCount @ 768 (UBO 1440), iCoverRects @ 784 (UBO 1456).
    void testCovers()
    {
        constexpr int kMaxCovers = PhosphorAnimationShaders::AnimationShaderContract::kMaxCovers;
        AnimationUniformExtension ext;
        std::array<char, 848> buf{};
        ext.write(buf.data(), 0);
        // No covers is the default: the pack plays on the whole window.
        QCOMPARE(intAt(buf, 768), 0);

        QVector<QVector4D> covers;
        for (int i = 0; i < kMaxCovers + 1; ++i) {
            const float base = 10.0f * static_cast<float>(i);
            covers.append(QVector4D(base + 1.0f, base + 2.0f, base + 3.0f, base + 4.0f));
        }
        ext.clearDirty();
        ext.setICovers(covers);
        QVERIFY(ext.isDirty());
        ext.write(buf.data(), 0);
        // The covers past the last entry are dropped.
        QCOMPARE(intAt(buf, 768), kMaxCovers);
        for (int i = 0; i < kMaxCovers; ++i) {
            for (int c = 0; c < 4; ++c) {
                QCOMPARE(floatAt(buf, 784 + 16 * i + 4 * c), covers[i][c]);
            }
        }
        ext.clearDirty();
        ext.setICovers(covers);
        QVERIFY(!ext.isDirty());

        // Fewer covers clear the entries that are not used any more.
        ext.setICovers({covers[1]});
        QVERIFY(ext.isDirty());
        ext.write(buf.data(), 0);
        QCOMPARE(intAt(buf, 768), 1);
        QCOMPARE(floatAt(buf, 784), covers[1].x());
        QCOMPARE(floatAt(buf, 800), 0.0f);
        ext.setICovers({});
        ext.write(buf.data(), 0);
        QCOMPARE(intAt(buf, 768), 0);
        QCOMPARE(floatAt(buf, 784), 0.0f);
    }

    // write() honors its `offset` argument — the daemon hands it
    // sizeof(BaseUniforms) so the extension lands after the base block.
    void testWriteHonoursOffset()
    {
        AnimationUniformExtension ext;
        ext.setIAnchorRectInTexture(QVector4D(0.25f, 0.5f, 0.75f, 1.0f));
        std::array<char, 16 + AnimationUniformExtension::kExtensionBytes> buf{};
        ext.write(buf.data(), 16);
        float v = 0.0f;
        std::memcpy(&v, buf.data() + 16 + 32, sizeof(float)); // iAnchorRectInTexture.x
        QCOMPARE(v, 0.25f);
    }

    // A fresh extension reports dirty (the initial UBO upload must
    // happen). clearDirty() resets it; a setter with a CHANGED value
    // re-dirties; a setter with the SAME value does NOT — no redundant
    // upload under the static-popup reuse path.
    void testDirtyTracking()
    {
        AnimationUniformExtension ext;
        QVERIFY(ext.isDirty());

        ext.clearDirty();
        QVERIFY(!ext.isDirty());

        ext.setIAnchorRectInTexture(QVector4D(0.0f, 0.0f, 0.5f, 0.5f));
        QVERIFY(ext.isDirty());

        ext.clearDirty();
        ext.setIAnchorRectInTexture(QVector4D(0.0f, 0.0f, 0.5f, 0.5f));
        QVERIFY(!ext.isDirty());

        // The tail setters follow the same identity-write contract — pin
        // one of the vector-list setters too, since their equality check
        // compares whole lists rather than scalars.
        ext.setIMoveTrail({QVector2D(1.0f, 2.0f)});
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.setIMoveTrail({QVector2D(1.0f, 2.0f)});
        QVERIFY(!ext.isDirty());

        ext.setILayerRectInTexture(QVector4D(0.1f, 0.1f, 0.8f, 0.8f));
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.setILayerRectInTexture(QVector4D(0.1f, 0.1f, 0.8f, 0.8f));
        QVERIFY(!ext.isDirty());

        ext.setIWindowOpacity(0.5f);
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.setIWindowOpacity(0.5f);
        QVERIFY(!ext.isDirty());

        ext.setIHasSurfaceLayer(true);
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.setIHasSurfaceLayer(true);
        QVERIFY(!ext.isDirty());

        ext.setIOutputLinearColor(true);
        QVERIFY(ext.isDirty());
        ext.clearDirty();
        ext.setIOutputLinearColor(true);
        QVERIFY(!ext.isDirty());
    }
};

QTEST_APPLESS_MAIN(TestAnimationUniformExtension)
#include "test_animationuniformextension.moc"
