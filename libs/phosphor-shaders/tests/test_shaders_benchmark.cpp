// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShaders/CustomParamsKey.h>
#include <PhosphorShaders/ShaderEntryPoint.h>
#include <PhosphorShaders/ShaderIncludeResolver.h>
#include <PhosphorShaders/ShaderParamPreamble.h>
#include <PhosphorShaders/ShaderRegistry.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>

namespace {

QString makeRealisticGlsl(int bodyLines, bool includeDirective = false, bool hasMain = true)
{
    QString s;
    s.reserve(bodyLines * 48 + 512);
    s += QStringLiteral(
        "/* Multi-line header license comment\n"
        " * Line two with // #version decoy\n"
        " * Line three */\n"
        "// Another comment before version\n"
        "#version 450\n");
    if (includeDirective) {
        s += QStringLiteral("#include \"shared_math.glsl\"\n");
        s += QStringLiteral("#include \"shared_color.glsl\"\n");
    }
    s += QStringLiteral(
        "layout(location = 0) in vec2 vTexCoord;\n"
        "layout(location = 0) out vec4 fragColor;\n");
    for (int i = 0; i < bodyLines; ++i) {
        s += QStringLiteral("float helper_%1(float x) { return sin(x * 1.%1) * 0.5 + 0.5; }\n").arg(i);
    }
    if (hasMain) {
        s += QStringLiteral("void main() {\n    fragColor = vec4(vTexCoord, helper_0(vTexCoord.x), 1.0);\n}\n");
    } else {
        s += QStringLiteral("vec4 pEffect(vec2 uv) {\n    return vec4(uv, helper_0(uv.x), 1.0);\n}\n");
    }
    return s;
}

QList<PhosphorShaders::PreambleParam> makePreambleParams()
{
    using PhosphorShaders::PreambleParam;
    QList<PreambleParam> list;
    list.reserve(24);
    for (int i = 0; i < 16; ++i) {
        PreambleParam p;
        p.id = QStringLiteral("param_%1").arg(i);
        p.pool = PreambleParam::Pool::Scalar;
        p.explicitSlot = (i % 4 == 0) ? (i + 2) : -1;
        list.append(p);
    }
    for (int i = 0; i < 6; ++i) {
        PreambleParam p;
        p.id = QStringLiteral("tint_%1").arg(i);
        p.pool = PreambleParam::Pool::Color;
        p.explicitSlot = (i == 0) ? 2 : -1;
        list.append(p);
    }
    for (int i = 0; i < 2; ++i) {
        PreambleParam p;
        p.id = QStringLiteral("tex_%1").arg(i);
        p.pool = PreambleParam::Pool::Image;
        p.explicitSlot = -1;
        list.append(p);
    }
    return list;
}

} // namespace

class TestShadersBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void benchCustomParamsAndColorsKeys()
    {
        qsizetype totalLen = 0;
        QBENCHMARK {
            for (int i = 0; i < PhosphorShaders::CustomParams::kFlatSlotCount; ++i) {
                totalLen += PhosphorShaders::CustomParams::slotKey(i).size();
                totalLen += PhosphorShaders::CustomParams::glslAccessor(i).size();
            }
            for (int i = 0; i < PhosphorShaders::CustomColors::kColorCount; ++i) {
                totalLen += PhosphorShaders::CustomColors::colorKey(i).size();
                totalLen += PhosphorShaders::CustomColors::glslAccessor(i).size();
            }
        }
        QVERIFY(totalLen > 0);
    }

    void benchBuildParamPreamble()
    {
        const auto params = makePreambleParams();
        QString out;
        QBENCHMARK {
            out = PhosphorShaders::buildParamPreamble(params);
        }
        QVERIFY(out.contains(QLatin1String("#define p_param_0")));
    }

    void benchVersionDirectiveEnd()
    {
        const QString src = makeRealisticGlsl(120);
        int pos = -1;
        QBENCHMARK {
            pos = PhosphorShaders::versionDirectiveEnd(src);
        }
        QVERIFY(pos > 0);
    }

    void benchKwinGlesDialect()
    {
        const QString src = makeRealisticGlsl(200);
        QString out;
        QBENCHMARK {
            out = PhosphorShaders::kwinGlesDialect(src);
        }
        QVERIFY(out.startsWith(QLatin1String("#version 300 es")));
    }

    void benchExpandIncludes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeHeader = [&](const QString& name, int lines) -> bool {
            QFile f(dir.filePath(name));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                return false;
            }
            for (int i = 0; i < lines; ++i) {
                const QByteArray line =
                    QStringLiteral("float inc_%1_%2(float v) { return v * 0.5; }\n").arg(name.left(4)).arg(i).toUtf8();
                if (f.write(line) != line.size()) {
                    return false;
                }
            }
            return true;
        };
        QVERIFY(writeHeader(QStringLiteral("shared_math.glsl"), 80));
        QVERIFY(writeHeader(QStringLiteral("shared_color.glsl"), 80));

        const QString mainSrc = makeRealisticGlsl(120, /*includeDirective=*/true);
        const QStringList includePaths = {dir.path()};
        QString err;
        QString expanded;
        QBENCHMARK {
            expanded = PhosphorShaders::ShaderIncludeResolver::expandIncludes(mainSrc, dir.path(), includePaths, &err);
        }
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(expanded.size() > mainSrc.size());
    }

    void benchComposeEntryPoint()
    {
        const QString src = makeRealisticGlsl(150, /*includeDirective=*/false, /*hasMain=*/false);
        const QList<PhosphorShaders::EntryCandidate> candidates = {
            {QStringLiteral("pZone"), QStringLiteral("void main() { fragColor = pZone(vTexCoord); }")},
            {QStringLiteral("pIn"),
             QStringLiteral("void main() { fragColor = pIn(vTexCoord); }"),
             {QStringLiteral("pOut")}},
            {QStringLiteral("pSurface"), QStringLiteral("void main() { fragColor = pSurface(vTexCoord); }")},
            {QStringLiteral("pEffect"), QStringLiteral("void main() { fragColor = pEffect(vTexCoord); }")},
        };
        QString out;
        QBENCHMARK {
            out = PhosphorShaders::composeEntryPoint(src, candidates);
        }
        QVERIFY(out.contains(QLatin1String("void main()")));
    }

    void benchTranslateParamsToUniforms()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString packDir = dir.filePath(QStringLiteral("demo-pack"));
        QVERIFY(QDir().mkpath(packDir));
        {
            QFile frag(packDir + QStringLiteral("/effect.frag"));
            QVERIFY(frag.open(QIODevice::WriteOnly | QIODevice::Text));
            frag.write("#version 450\nvoid main() {}\n");
        }
        {
            QFile meta(packDir + QStringLiteral("/metadata.json"));
            QVERIFY(meta.open(QIODevice::WriteOnly | QIODevice::Text));
            meta.write(
                "{"
                "\"id\":\"demo-pack\","
                "\"name\":\"Demo Pack\","
                "\"fragmentShader\":\"effect.frag\","
                "\"parameters\":["
                "{\"id\":\"p0\",\"name\":\"P0\",\"type\":\"float\",\"default\":0.5,\"min\":0.0,\"max\":1.0},"
                "{\"id\":\"p1\",\"name\":\"P1\",\"type\":\"float\",\"default\":0.5,\"min\":0.0,\"max\":1.0},"
                "{\"id\":\"p2\",\"name\":\"P2\",\"type\":\"float\",\"default\":0.5,\"min\":0.0,\"max\":1.0},"
                "{\"id\":\"p3\",\"name\":\"P3\",\"type\":\"float\",\"default\":0.5,\"min\":0.0,\"max\":1.0},"
                "{\"id\":\"p4\",\"name\":\"P4\",\"type\":\"int\",\"default\":2,\"min\":0,\"max\":10},"
                "{\"id\":\"p5\",\"name\":\"P5\",\"type\":\"int\",\"default\":3,\"min\":0,\"max\":10},"
                "{\"id\":\"p6\",\"name\":\"P6\",\"type\":\"bool\",\"default\":true},"
                "{\"id\":\"p7\",\"name\":\"P7\",\"type\":\"bool\",\"default\":false},"
                "{\"id\":\"c0\",\"name\":\"C0\",\"type\":\"color\",\"default\":\"#3B82F6\"},"
                "{\"id\":\"c1\",\"name\":\"C1\",\"type\":\"color\",\"default\":\"#A855F7\"},"
                "{\"id\":\"c2\",\"name\":\"C2\",\"type\":\"color\",\"default\":\"#22C55E\"},"
                "{\"id\":\"c3\",\"name\":\"C3\",\"type\":\"color\",\"default\":\"#F97316\"}"
                "]}");
        }

        PhosphorShaders::ShaderRegistry registry;
        registry.addSearchPath(dir.path(), PhosphorFsLoader::LiveReload::Off);
        const auto shaders = registry.availableShaders();
        QCOMPARE(shaders.size(), 1);
        const QString id = shaders.constFirst().id;

        QVariantMap stored;
        stored.insert(QStringLiteral("p0"), 0.75);
        stored.insert(QStringLiteral("p1"), 0.25);
        stored.insert(QStringLiteral("p4"), 5);
        stored.insert(QStringLiteral("p6"), false);
        stored.insert(QStringLiteral("c0"), QStringLiteral("#FF00AA"));
        stored.insert(QStringLiteral("c1"), QStringLiteral("#00FF88"));

        QVariantMap translated;
        QBENCHMARK {
            translated = registry.translateParamsToUniforms(id, stored);
        }
        QCOMPARE(translated.size(), 12);
    }
};

QTEST_MAIN(TestShadersBenchmark)
#include "test_shaders_benchmark.moc"
