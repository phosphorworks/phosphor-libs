// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/AppProfile.h>
#include <PhosphorPackages/PackageIndex.h>
#include <PhosphorPackages/Source.h>
#include <PhosphorPackages/TreeHash.h>
#include <PhosphorPackages/Version.h>

#include <QByteArray>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QTest>

#include <algorithm>
#include <array>
#include <cstddef>

using namespace PhosphorPackages;

namespace {

AppProfile makeProfile()
{
    AppProfile profile;
    profile.apiVersion = 1;
    profile.codeSuffixes = {QStringLiteral(".luau"), QStringLiteral(".glsl")};
    profile.permissionNames = {QStringLiteral("network"), QStringLiteral("clipboard"), QStringLiteral("fs")};
    return profile;
}

QByteArray buildIndexJson(int entryCount)
{
    QJsonObject packages;
    const QString commit(40, QLatin1Char('a'));
    const QString tree = QStringLiteral("sha256-") + QString(64, QLatin1Char('b'));
    for (int i = 0; i < entryCount; ++i) {
        const QString id = QStringLiteral("pkg_%1").arg(i);
        QJsonObject versions;
        for (int v = 0; v < 2; ++v) {
            versions.insert(QStringLiteral("1.%1.0").arg(v),
                            QJsonObject{
                                {QStringLiteral("commit"), commit},
                                {QStringLiteral("tree"), tree},
                                {QStringLiteral("permissions"), QJsonArray{QStringLiteral("clipboard")}},
                            });
        }
        packages.insert(id,
                        QJsonObject{
                            {QStringLiteral("source"), QStringLiteral("gh:phosphorworks/pkg-%1").arg(i)},
                            {QStringLiteral("kind"), QStringLiteral("package")},
                            {QStringLiteral("name"), QStringLiteral("Package %1").arg(i)},
                            {QStringLiteral("description"),
                             QStringLiteral("Sample utility package number %1 for search and layout").arg(i)},
                            {QStringLiteral("versions"), versions},
                        });
    }
    return QJsonDocument(QJsonObject{
                             {QStringLiteral("indexVersion"), PackageIndex::FormatVersion},
                             {QStringLiteral("packages"), packages},
                         })
        .toJson(QJsonDocument::Compact);
}

} // namespace

class TestPhosphorPackagesBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void version_parseAndRange_16()
    {
        const std::array<QString, 8> versions = {
            QStringLiteral("0.1.0"),      QStringLiteral("1.2.3"),  QStringLiteral("12.345.6789"),
            QStringLiteral("999999.0.1"), QStringLiteral("v1.2.3"), QStringLiteral("01.2.3"),
            QStringLiteral("1.2"),        QStringLiteral("abc"),
        };
        const std::array<QString, 8> ranges = {
            QStringLiteral("^1.2.3"), QStringLiteral(">=1.0.0 <2.0.0"),
            QStringLiteral("~0.4.2"), QStringLiteral("=2.3.4"),
            QStringLiteral("*"),      QStringLiteral(">=1.0 <=1.5.0"),
            QStringLiteral("^0.0.5"), QStringLiteral(">1.2 <3.0.0"),
        };
        int valid = 0;
        QBENCHMARK {
            int count = 0;
            for (const QString& s : versions) {
                if (Version::parse(s).has_value() || Version::fromTag(s).has_value()) {
                    ++count;
                }
            }
            for (const QString& r : ranges) {
                if (VersionRange::parse(r).has_value()) {
                    ++count;
                }
            }
            valid = count;
        }
        QCOMPARE(valid, 13);
    }

    void profile_checkFileAndIds_64()
    {
        const AppProfile profile = makeProfile();
        const QByteArray textContent("return { ok = true }\n");
        const QString validHash = QStringLiteral("sha256-") + QString(64, QLatin1Char('f'));
        const QString ghSpec = QStringLiteral("gh:PhosphorWorks/Example-Pkg_1");
        const QString pkgId = QStringLiteral("example_pkg-123");
        const QString idxName = QStringLiteral("official-index-1");
        const std::array<QString, 4> paths = {
            QStringLiteral("src/init.luau"),
            QStringLiteral("shaders/effect.glsl"),
            QStringLiteral("README.md"),
            QStringLiteral("assets/palette.json"),
        };

        int passed = 0;
        QBENCHMARK {
            int count = 0;
            for (int i = 0; i < 64; ++i) {
                if (isPackageId(pkgId) && isIndexName(idxName) && isTreeHash(validHash)
                    && Source::parse(ghSpec).has_value()
                    && profile.checkFile(paths[static_cast<std::size_t>(i & 3)], textContent, false).isEmpty()) {
                    ++count;
                }
            }
            passed = count;
        }
        QCOMPARE(passed, 64);
    }

    void tree_hashOfAndFind_128files()
    {
        Tree tree;
        tree.files.reserve(128);
        for (int i = 0; i < 128; ++i) {
            const QString path = QStringLiteral("dir_%1/file_%2.luau")
                                     .arg(i / 16, 2, 10, QLatin1Char('0'))
                                     .arg(i, 3, 10, QLatin1Char('0'));
            const QByteArray digest = QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256);
            tree.files.append(TreeFile{path, 1024 + i, digest});
        }
        std::sort(tree.files.begin(), tree.files.end(), [](const TreeFile& a, const TreeFile& b) {
            return a.path.toUtf8() < b.path.toUtf8();
        });

        QString lastHash;
        int found = 0;
        QBENCHMARK {
            lastHash = Tree::hashOf(tree.files);
            int hits = 0;
            for (int i = 0; i < 32; ++i) {
                if (tree.find(tree.files.at(i * 4).path) != nullptr) {
                    ++hits;
                }
            }
            found = hits;
        }
        QVERIFY(isTreeHash(lastHash));
        QCOMPARE(found, 32);
    }

    void packageIndex_parse_256entries()
    {
        const AppProfile profile = makeProfile();
        const QByteArray json = buildIndexJson(256);
        int count = 0;
        QString lastErr;
        QBENCHMARK {
            PackageIndex idx;
            lastErr = PackageIndex::parse(json, profile, idx, false);
            count = static_cast<int>(idx.packages.size());
        }
        QVERIFY(lastErr.isEmpty());
        QCOMPARE(count, 256);
    }

    void packageIndex_search_512entries()
    {
        const AppProfile profile = makeProfile();
        const QByteArray json = buildIndexJson(512);
        PackageIndex idx;
        QCOMPARE(PackageIndex::parse(json, profile, idx, false), QString());

        int matches = 0;
        QBENCHMARK {
            const QList<IndexEntry> found = idx.search(QStringLiteral("utility layout 42"));
            matches = static_cast<int>(found.size());
        }
        QVERIFY(matches >= 1);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorPackagesBenchmark)

#include "test_packages_benchmark.moc"
