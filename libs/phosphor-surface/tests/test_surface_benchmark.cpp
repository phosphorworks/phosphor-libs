// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurface/DecorationProfile.h>
#include <PhosphorSurface/DecorationProfileTree.h>
#include <PhosphorSurface/DecorationSurfaceRegistry.h>
#include <PhosphorSurface/SurfaceChainCompose.h>
#include <PhosphorSurface/SurfaceShaderContract.h>
#include <PhosphorSurface/SurfaceShaderEffect.h>
#include <PhosphorSurface/SurfaceShaderRegistry.h>
#include <PhosphorSurface/SurfaceThemeResolve.h>
#include <PhosphorSurface/SurfaceUniformProfile.h>
#include <PhosphorSurface/SurfaceWindowStateResolve.h>

#include <QColor>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <memory>

using namespace PhosphorSurfaceShaders;

namespace {

PhosphorShaders::UboFrameState makeFrameState()
{
    PhosphorShaders::UboFrameState s;
    s.time = 12.5f;
    s.yUpInNDC = true;
    s.qtOpacity = 0.92f;
    s.surfaceScale = 2.0f;
    s.surfaceFocused = 0.75f;
    s.surfaceSize[0] = 1920.0f;
    s.surfaceSize[1] = 1080.0f;
    s.surfaceFrameTopLeft[0] = 16.0f;
    s.surfaceFrameTopLeft[1] = 16.0f;
    s.surfaceFrameSize[0] = 1888.0f;
    s.surfaceFrameSize[1] = 1048.0f;
    s.hasBackdrop = 1.0f;
    s.backdropRect[0] = 0.1f;
    s.backdropRect[1] = 0.2f;
    s.backdropRect[2] = 0.5f;
    s.backdropRect[3] = 0.6f;
    for (int i = 0; i < 8; ++i) {
        for (int c = 0; c < 4; ++c) {
            s.customParams[i][c] = static_cast<float>(i * 4 + c) * 0.25f;
        }
    }
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 4; ++c) {
            s.customColors[i][c] = static_cast<float>(i) * 0.05f + static_cast<float>(c) * 0.01f;
        }
    }
    for (int i = 0; i < 4; ++i) {
        s.channelResolution[i][0] = static_cast<float>(960 >> i);
        s.channelResolution[i][1] = static_cast<float>(540 >> i);
        s.textureResolution[i][0] = static_cast<float>(256 << i);
        s.textureResolution[i][1] = static_cast<float>(256 << i);
    }
    s.audioSpectrumSize = 32;
    s.mouseX = 640.0f;
    s.mouseY = 360.0f;
    return s;
}

SurfaceShaderEffect::ParameterInfo makeParam(const QString& id, const QString& type, const QVariant& def)
{
    SurfaceShaderEffect::ParameterInfo p;
    p.id = id;
    p.name = id;
    p.type = type;
    p.defaultValue = def;
    return p;
}

SurfaceShaderEffect makeBorderEffect(const QString& sourceDir = QString())
{
    SurfaceShaderEffect e;
    e.id = QStringLiteral("border");
    e.name = QStringLiteral("Border");
    e.fragmentShaderPath = QStringLiteral("/tmp/border/effect.frag");
    e.sourceDir = sourceDir;
    e.paddingParam = QStringLiteral("outerMargin");
    e.providesBorder = true;
    e.parameters = {
        makeParam(QStringLiteral("borderWidth"), QStringLiteral("float"), 2.0),
        makeParam(QStringLiteral("cornerRadius"), QStringLiteral("float"), 10.0),
        makeParam(QStringLiteral("outerMargin"), QStringLiteral("float"), 12.0),
        makeParam(QStringLiteral("roundBottomCorners"), QStringLiteral("bool"), true),
        makeParam(QStringLiteral("squareWhenMaximized"), QStringLiteral("bool"), true),
        makeParam(QStringLiteral("hideWhenMaximized"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useWindowAccent"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useThemeNeutral"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("useSystemAccent"), QStringLiteral("bool"), true),
        makeParam(QStringLiteral("frameContrast"), QStringLiteral("float"), 0.25),
        makeParam(QStringLiteral("activeColor"), QStringLiteral("color"), QColor(0x33, 0x99, 0xff, 0xff)),
        makeParam(QStringLiteral("inactiveColor"), QStringLiteral("color"), QColor(0x66, 0x66, 0x66, 0xcc)),
        makeParam(QStringLiteral("useThemeTint"), QStringLiteral("bool"), false),
        makeParam(QStringLiteral("glowColor"), QStringLiteral("color"), QColor(0x33, 0x99, 0xff, 0x80)),
        makeParam(QStringLiteral("shadowColor"), QStringLiteral("color"), QColor(0x00, 0x00, 0x00, 0x99)),
    };
    e.textures = {
        {QStringLiteral("noise.png"), QStringLiteral("repeat")},
        {QStringLiteral("mask.png"), QStringLiteral("clamp")},
    };
    return e;
}

SurfaceShaderEffect makeMultipassEffect()
{
    SurfaceShaderEffect e = makeBorderEffect();
    e.id = QStringLiteral("glow");
    e.animated = true;
    e.isMultipass = true;
    e.bufferShaderPaths = {
        QStringLiteral("/tmp/glow/down0.frag"),
        QStringLiteral("/tmp/glow/down1.frag"),
        QStringLiteral("/tmp/glow/up0.frag"),
    };
    e.bufferScale = 0.5;
    e.bufferScales = {0.5, 0.25, 0.5};
    e.bufferWrap = QStringLiteral("clamp");
    e.bufferFilter = QStringLiteral("linear");
    return e;
}

void writePackToDisk(const QString& rootDir, const QString& packId, bool declaresRoundBottom, bool defaultRoundBottom)
{
    const QString packDir = rootDir + QLatin1Char('/') + packId;
    QDir().mkpath(packDir);

    QFile frag(packDir + QStringLiteral("/effect.frag"));
    if (frag.open(QIODevice::WriteOnly)) {
        frag.write("vec4 pSurface(vec2 uv) { return vec4(1.0); }\n");
        frag.close();
    }

    QJsonArray params;
    auto addParam = [&params](const QString& id, const QString& type, const QJsonValue& def) {
        QJsonObject o;
        o.insert(QLatin1String("id"), id);
        o.insert(QLatin1String("type"), type);
        o.insert(QLatin1String("default"), def);
        params.append(o);
    };
    addParam(QStringLiteral("borderWidth"), QStringLiteral("float"), 2.0);
    addParam(QStringLiteral("cornerRadius"), QStringLiteral("float"), 8.0);
    addParam(QStringLiteral("activeColor"), QStringLiteral("color"), QStringLiteral("#ff3399ff"));
    addParam(QStringLiteral("inactiveColor"), QStringLiteral("color"), QStringLiteral("#cc666666"));
    if (declaresRoundBottom) {
        addParam(QStringLiteral("roundBottomCorners"), QStringLiteral("bool"), defaultRoundBottom);
    }

    QJsonObject meta;
    meta.insert(QLatin1String("id"), packId);
    meta.insert(QLatin1String("name"), packId);
    meta.insert(QLatin1String("fragmentShader"), QStringLiteral("effect.frag"));
    meta.insert(QLatin1String("parameters"), params);

    QFile mf(packDir + QStringLiteral("/metadata.json"));
    if (mf.open(QIODevice::WriteOnly)) {
        mf.write(QJsonDocument(meta).toJson(QJsonDocument::Compact));
        mf.close();
    }
}

} // namespace

class TestSurfaceBenchmark : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_packDir;
    std::unique_ptr<SurfaceShaderRegistry> m_registry;
    SurfaceShaderEffect m_inMemoryEffect;
    SurfaceShaderEffect m_multipassEffect;
    QVariantMap m_friendlyParams;
    QVariantMap m_allPackParams;
    QStringList m_chain;
    SurfaceThemeColors m_theme;
    DecorationProfileTree m_deepTree;
    DecorationProfileTree m_emptyOverridesTree;
    DecorationProfileTree m_userTree;
    DecorationProfileTree m_seedTree;

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphorsurfaceshaders.*.debug=false\n"
                           "phosphorsurfaceshaders.*.info=false"));

        resetDecorationSurfaces();
        registerDecorationSurfaces({
            {QStringLiteral("window.tiled.active"), false, false},
            {QStringLiteral("window.floating"), false, false},
            {QStringLiteral("osd"), false, false},
            {QStringLiteral("popup.menu"), false, false},
            {QStringLiteral("popup.tooltip"), false, false},
            {QStringLiteral("shell.panel"), true, true},
            {QStringLiteral("custom"), false, true},
        });

        m_packDir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_packDir->isValid());
        writePackToDisk(m_packDir->path(), QStringLiteral("backdrop"), false, false);
        writePackToDisk(m_packDir->path(), QStringLiteral("border"), true, true);
        writePackToDisk(m_packDir->path(), QStringLiteral("glow"), true, false);

        m_registry = std::make_unique<SurfaceShaderRegistry>();
        m_registry->addSearchPath(m_packDir->path(), PhosphorFsLoader::LiveReload::Off);
        QVERIFY(m_registry->hasEffect(QStringLiteral("border")));

        m_inMemoryEffect = makeBorderEffect();
        m_multipassEffect = makeMultipassEffect();

        m_friendlyParams = {
            {QStringLiteral("borderWidth"), 3.0},
            {QStringLiteral("cornerRadius"), 12.0},
            {QStringLiteral("outerMargin"), 18.0},
            {QStringLiteral("roundBottomCorners"), true},
            {QStringLiteral("activeColor"), QStringLiteral("#ff22aaff")},
            {QStringLiteral("inactiveColor"), QColor(0x55, 0x55, 0x55, 0xaa)},
        };

        m_chain = {QStringLiteral("backdrop"), QStringLiteral("border"), QStringLiteral("glow")};
        m_allPackParams = {
            {QStringLiteral("backdrop"), QVariantMap{{QStringLiteral("blurRadius"), 12.0}}},
            {QStringLiteral("border"), QVariantMap{{QStringLiteral("borderWidth"), 2.0}}},
            {QStringLiteral("glow"), QVariantMap{{QStringLiteral("roundBottomCorners"), false}}},
        };

        m_theme.accent = QColor(0x3d, 0xae, 0xe9);
        m_theme.inactive = QColor(0x7f, 0x8c, 0x8d);
        m_theme.background = QColor(0x23, 0x26, 0x29);
        m_theme.foreground = QColor(0xef, 0xf0, 0xf1);
        m_theme.windowAccent = QColor(0xe6, 0x7e, 0x22);

        DecorationProfile base;
        base.chain = QStringList{QStringLiteral("border")};
        base.parameters = QVariantMap{{QStringLiteral("border"), QVariantMap{{QStringLiteral("borderWidth"), 2.0}}}};
        m_emptyOverridesTree.setBaseline(base);

        m_deepTree.setBaseline(base);
        DecorationProfile win;
        win.disabledPacks = QStringList{QStringLiteral("glow")};
        m_deepTree.setOverride(QStringLiteral("window"), win);
        DecorationProfile tiled;
        tiled.chain = QStringList{QStringLiteral("backdrop"), QStringLiteral("border")};
        m_deepTree.setOverride(QStringLiteral("window.tiled"), tiled);
        DecorationProfile active;
        active.parameters = QVariantMap{{QStringLiteral("border"), QVariantMap{{QStringLiteral("borderWidth"), 3.0}}}};
        m_deepTree.setOverride(QStringLiteral("window.tiled.active"), active);

        m_userTree.setBaseline(base);
        DecorationProfile userPopup;
        userPopup.parameters =
            QVariantMap{{QStringLiteral("border"), QVariantMap{{QStringLiteral("cornerRadius"), 10.0}}}};
        m_userTree.setOverride(QStringLiteral("popup"), userPopup);
        DecorationProfile userOsd;
        userOsd.presetIds = QVariantMap{{QStringLiteral("glow"), QStringLiteral("soft")}};
        m_userTree.setOverride(QStringLiteral("osd"), userOsd);

        DecorationProfile seedP;
        seedP.chain = QStringList{QStringLiteral("border"), QStringLiteral("glow")};
        seedP.parameters = QVariantMap{
            {QStringLiteral("border"), QVariantMap{{QStringLiteral("borderWidth"), 1.5}}},
            {QStringLiteral("glow"), QVariantMap{{QStringLiteral("glowSize"), 16.0}}},
        };
        m_seedTree.setBaseline(seedP);
        for (const QString& path :
             {QStringLiteral("window.tiled"), QStringLiteral("window.floating"), QStringLiteral("osd"),
              QStringLiteral("popup.menu"), QStringLiteral("popup.tooltip"), QStringLiteral("shell.panel")}) {
            m_seedTree.setOverride(path, seedP);
        }
    }

    void cleanupTestCase()
    {
        resetDecorationSurfaces();
    }

    void uniformProfile_fill()
    {
        SurfaceUniformProfile profile;
        const PhosphorShaders::UboFrameState state = makeFrameState();
        qint64 sink = 0;
        QBENCHMARK {
            profile.fill(state);
            sink += static_cast<qint64>(static_cast<const float*>(profile.data())[5] < 0.0f ? 1 : 0);
        }
        QVERIFY(sink > 0);
    }

    void translateSurfaceParams_byEffect()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QVariantMap out = SurfaceShaderRegistry::translateSurfaceParams(m_inMemoryEffect, m_friendlyParams);
            sink += out.size();
        }
        QVERIFY(sink > 0);
    }

    void translateSurfaceParams_byId()
    {
        const QString id = QStringLiteral("border");
        qint64 sink = 0;
        QBENCHMARK {
            const QVariantMap out = m_registry->translateSurfaceParams(id, m_friendlyParams);
            sink += out.size();
        }
        QVERIFY(sink > 0);
    }

    void resolveThemeParamColors_windowAccent()
    {
        QVariantMap base = m_friendlyParams;
        base.insert(QStringLiteral("useWindowAccent"), true);
        base.insert(QStringLiteral("useThemeTint"), true);
        qint64 sink = 0;
        QBENCHMARK {
            QVariantMap copy = base;
            resolveThemeParamColors(m_inMemoryEffect, copy, m_theme);
            sink += copy.size();
        }
        QVERIFY(sink > 0);
    }

    void resolveThemeParamColors_themeNeutral()
    {
        QVariantMap base = m_friendlyParams;
        base.insert(QStringLiteral("useThemeNeutral"), true);
        base.insert(QStringLiteral("useThemeTint"), true);
        SurfaceThemeColors noWindowAccent = m_theme;
        noWindowAccent.windowAccent = QColor();
        qint64 sink = 0;
        QBENCHMARK {
            QVariantMap copy = base;
            resolveThemeParamColors(m_inMemoryEffect, copy, noWindowAccent);
            sink += copy.size();
        }
        QVERIFY(sink > 0);
    }

    void resolveWindowStateParams_maximized()
    {
        qint64 sink = 0;
        QBENCHMARK {
            QVariantMap copy = m_friendlyParams;
            sink += resolveWindowStateParams(m_inMemoryEffect, copy, true, true) ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }

    void composeStageMap_multipass()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QVariantMap stage = composeStageMap(m_multipassEffect, m_friendlyParams, 0.75);
            sink += stage.size();
        }
        QVERIFY(sink > 0);
    }

    void chainRoundBottomCorners_threePacks()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QVariant v = chainRoundBottomCorners(*m_registry, m_chain, m_allPackParams);
            sink += v.isValid() ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }

    void paddingRequest_override()
    {
        double sink = 0.0;
        QBENCHMARK {
            sink += paddingRequest(m_inMemoryEffect, m_friendlyParams);
        }
        QVERIFY(sink > 0.0);
    }

    void decorationPathIsBaselineIsolated_miss()
    {
        const QString path = QStringLiteral("window.tiled.active");
        qint64 sink = 0;
        QBENCHMARK {
            sink += decorationPathIsBaselineIsolated(path) ? 1 : 0;
        }
        QCOMPARE(sink, 0);
    }

    void decorationPathIsBaselineIsolated_hit()
    {
        const QString path = QStringLiteral("shell.panel.clock");
        qint64 sink = 0;
        QBENCHMARK {
            sink += decorationPathIsBaselineIsolated(path) ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }

    void decorationSurfaceSupported_openSubtree()
    {
        const QString path = QStringLiteral("custom.widget.header");
        qint64 sink = 0;
        QBENCHMARK {
            sink += decorationSurfaceSupported(path) ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }

    void profileTree_resolve_deep()
    {
        const QString path = QStringLiteral("window.tiled.active");
        qint64 sink = 0;
        QBENCHMARK {
            const DecorationProfile p = m_deepTree.resolve(path);
            sink += p.effectiveChain().size();
        }
        QVERIFY(sink > 0);
    }

    void profileTree_resolve_noOverrides()
    {
        const QString path = QStringLiteral("window.tiled.active");
        qint64 sink = 0;
        QBENCHMARK {
            const DecorationProfile p = m_emptyOverridesTree.resolve(path);
            sink += p.effectiveChain().size();
        }
        QVERIFY(sink > 0);
    }

    void profileTree_withSeedDefaults()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const DecorationProfileTree merged = m_userTree.withSeedDefaults(m_seedTree);
            sink += merged.overriddenPaths().size();
        }
        QVERIFY(sink > 0);
    }
};

QTEST_GUILESS_MAIN(TestSurfaceBenchmark)
#include "test_surface_benchmark.moc"
