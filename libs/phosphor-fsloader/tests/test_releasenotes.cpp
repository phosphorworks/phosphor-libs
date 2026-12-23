// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/FileLimits.h>
#include <PhosphorFsLoader/ReleaseNotes.h>

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLoggingCategory>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtCore/QVariantMap>
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>

using namespace PhosphorFsLoader;

namespace {

Q_LOGGING_CATEGORY(lcTestReleaseNotes, "phosphorfsloader.test.releasenotes", QtInfoMsg)

QString writeFile(const QTemporaryDir& dir, const QString& name, const QByteArray& content)
{
    const QString path = dir.filePath(name);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return {};
    }
    file.write(content);
    file.close();
    return path;
}

QByteArray sampleReleasesJson()
{
    return QByteArray(R"json({
        "releases": [
            {
                "version": "1.0.0",
                "date": "2026-01-10",
                "highlights": [
                    "New: Initial release (#10)"
                ]
            },
            {
                "version": "1.2.0",
                "date": "2026-03-20",
                "notes": [
                    {
                        "kind": "note",
                        "title": "Migration note",
                        "paragraphs": ["First plain paragraph."]
                    },
                    {
                        "kind": "announcement",
                        "title": "Headline",
                        "paragraphs": ["Announcement paragraph one.", "Announcement paragraph two."]
                    },
                    {
                        "kind": "note",
                        "paragraphs": ["Second plain paragraph."]
                    },
                    {
                        "kind": "announcement",
                        "paragraphs": ["Second announcement."]
                    }
                ],
                "highlights": [
                    "New: Added multi-issue tracking (#12, #13)",
                    "Fixed: Resolved a startup race (#42)",
                    "Changed: Simplified layout spacing"
                ]
            },
            {
                "version": "1.1.0",
                "date": "2026-02-15",
                "notes": [
                    {
                        "kind": "note",
                        "paragraphs": ["Notes-only release."]
                    }
                ]
            },
            {
                "version": "2.0.0",
                "date": "2026-05-01",
                "highlights": [
                    "New: Future unreleased feature (#99)"
                ]
            }
        ]
    })json");
}

} // namespace

class TestReleaseNotes : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void embeddedSchemaExists()
    {
        QFile schema(QStringLiteral(":/phosphor/schemas/whatsnew.schema.json"));
        QVERIFY(schema.open(QIODevice::ReadOnly));
        QVERIFY(!schema.readAll().isEmpty());
    }

    void loadsSortsClampsAndOrdersNotes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString filePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());
        QVERIFY(!filePath.isEmpty());

        const ReleaseNotesLoadResult result =
            loadReleaseNotes(filePath, QStringLiteral("1.2.0"), &lcTestReleaseNotes());
        QVERIFY(!result.failed);
        QCOMPARE(result.releases.size(), 3);
        QCOMPARE(result.releases.at(0).version, QStringLiteral("1.2.0"));
        QCOMPARE(result.releases.at(1).version, QStringLiteral("1.1.0"));
        QCOMPARE(result.releases.at(2).version, QStringLiteral("1.0.0"));

        // Announcements sort ahead of plain notes while preserving order within each kind.
        const auto& notes = result.releases.at(0).notes;
        QCOMPARE(notes.size(), 4);
        QCOMPARE(notes.at(0).kind, QStringLiteral("announcement"));
        QCOMPARE(notes.at(0).title, QStringLiteral("Headline"));
        QCOMPARE(notes.at(0).paragraphs.size(), 2);
        QCOMPARE(notes.at(1).kind, QStringLiteral("announcement"));
        QCOMPARE(notes.at(1).title, QString());
        QCOMPARE(notes.at(2).kind, QStringLiteral("note"));
        QCOMPARE(notes.at(2).title, QStringLiteral("Migration note"));
        QCOMPARE(notes.at(3).kind, QStringLiteral("note"));
        QCOMPARE(notes.at(3).title, QString());

        // Single-issue, multi-issue, and issue-less highlights all pass validation.
        QCOMPARE(result.releases.at(0).highlights.size(), 3);
        QCOMPARE(result.releases.at(0).highlights.at(0), QStringLiteral("New: Added multi-issue tracking (#12, #13)"));

        // Notes-only release (no highlights) is valid.
        QVERIFY(result.releases.at(1).highlights.isEmpty());
        QCOMPARE(result.releases.at(1).notes.size(), 1);
    }

    void handlesPrereleaseAndInvalidAppVersions()
    {
        // SemVer 2.0.0 precedence checks.
        const QStringList ordered{
            QStringLiteral("1.0.0-1"),       QStringLiteral("1.0.0-alpha"),
            QStringLiteral("1.0.0-alpha.1"), QStringLiteral("1.0.0-alpha.beta"),
            QStringLiteral("1.0.0-beta"),    QStringLiteral("1.0.0-beta.2"),
            QStringLiteral("1.0.0-beta.11"), QStringLiteral("1.0.0-rc.1"),
            QStringLiteral("1.0.0-rc1"),     QStringLiteral("1.0.0"),
            QStringLiteral("1.0.1-alpha"),   QStringLiteral("1.0.1"),
        };
        for (qsizetype i = 0; i < ordered.size(); ++i) {
            QVERIFY2(isValidReleaseVersion(ordered.at(i)), qPrintable(ordered.at(i)));
            QCOMPARE(compareReleaseVersions(ordered.at(i), ordered.at(i)), 0);
            for (qsizetype j = i + 1; j < ordered.size(); ++j) {
                QVERIFY2(compareReleaseVersions(ordered.at(i), ordered.at(j)) < 0,
                         qPrintable(ordered.at(i) + QStringLiteral(" < ") + ordered.at(j)));
                QVERIFY2(compareReleaseVersions(ordered.at(j), ordered.at(i)) > 0,
                         qPrintable(ordered.at(j) + QStringLiteral(" > ") + ordered.at(i)));
            }
        }
        // Build metadata is validated and ignored for precedence.
        QVERIFY(isValidReleaseVersion(QStringLiteral("1.0.0+build.1")));
        QCOMPARE(compareReleaseVersions(QStringLiteral("1.0.0+build.1"), QStringLiteral("1.0.0+build.2")), 0);
        QCOMPARE(compareReleaseVersions(QStringLiteral("1.0.0-rc.1+git.abc"), QStringLiteral("1.0.0-rc.1")), 0);

        const QStringList invalidVersions{
            QString(),
            QStringLiteral("   "),
            QStringLiteral(" 1.0.0 "),
            QStringLiteral("v1.2.0"),
            QStringLiteral("not-a-version"),
            QStringLiteral("1.0.0foo"),
            QStringLiteral("1.0."),
            QStringLiteral("1..0"),
            QStringLiteral("1.0.0-"),
            QStringLiteral("1.0.0-+"),
            QStringLiteral("1.0.0-rc.1+"),
            QStringLiteral("1.0.0++build"),
            QStringLiteral("1.0.0-a..b"),
            QStringLiteral("1.0.0+a..b"),
            QStringLiteral("1.0.0-rc 1"),
        };
        for (const QString& bad : invalidVersions) {
            QVERIFY2(!isValidReleaseVersion(bad), qPrintable(bad));
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString filePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());

        // SemVer 2.0.0: 1.2.0-rc.2 < 1.2.0, so both 1.2.0 and 2.0.0 are clamped out.
        const auto rcResult = loadReleaseNotes(filePath, QStringLiteral("1.2.0-rc.2"));
        QVERIFY(!rcResult.failed);
        QCOMPARE(rcResult.releases.size(), 2);
        QCOMPARE(rcResult.releases.first().version, QStringLiteral("1.1.0"));

        // 1.1.0-alpha < 1.1.0, so only 1.0.0 remains.
        const auto alphaResult = loadReleaseNotes(filePath, QStringLiteral("1.1.0-alpha"));
        QVERIFY(!alphaResult.failed);
        QCOMPARE(alphaResult.releases.size(), 1);
        QCOMPARE(alphaResult.releases.first().version, QStringLiteral("1.0.0"));

        // Build metadata on a final version keeps 1.2.0 and clamps 2.0.0.
        const auto buildMetaResult = loadReleaseNotes(filePath, QStringLiteral("1.2.0+git.abc"));
        QVERIFY(!buildMetaResult.failed);
        QCOMPARE(buildMetaResult.releases.size(), 3);
        QCOMPARE(buildMetaResult.releases.first().version, QStringLiteral("1.2.0"));

        // Empty app version disables clamping.
        const auto unclamped = loadReleaseNotes(filePath);
        QVERIFY(!unclamped.failed);
        QCOMPARE(unclamped.releases.size(), 4);
        QCOMPARE(unclamped.releases.first().version, QStringLiteral("2.0.0"));

        // Malformed app version disables clamping rather than crashing.
        const auto malformedCap = loadReleaseNotes(filePath, QStringLiteral("1.1.0foo"));
        QVERIFY(!malformedCap.failed);
        QCOMPARE(malformedCap.releases.size(), 4);
    }

    void failsClosedOnInvalidInputs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // Empty or missing file.
        QVERIFY(loadReleaseNotes(QString()).failed);
        QVERIFY(loadReleaseNotes(dir.filePath(QStringLiteral("missing.json"))).failed);

        // Invalid JSON.
        const QString badJson = writeFile(dir, QStringLiteral("bad.json"), QByteArrayLiteral("{not json"));
        const auto badJsonRes = loadReleaseNotes(badJson);
        QVERIFY(badJsonRes.failed);
        QVERIFY(badJsonRes.releases.isEmpty());

        // Schema failure: missing required prefix on highlight.
        const QString badHighlight = writeFile(dir, QStringLiteral("bad_highlight.json"), QByteArrayLiteral(R"({
            "releases": [{
                "version": "1.0.0",
                "date": "2026-01-01",
                "highlights": ["Missing prefix"]
            }]
        })"));
        QVERIFY(loadReleaseNotes(badHighlight).failed);

        // Schema failure: doubled prefix on highlight.
        const QString doublePrefix = writeFile(dir, QStringLiteral("double_prefix.json"), QByteArrayLiteral(R"({
            "releases": [{
                "version": "1.0.0",
                "date": "2026-01-01",
                "highlights": ["New: Fixed: Doubled prefix"]
            }]
        })"));
        QVERIFY(loadReleaseNotes(doublePrefix).failed);

        // Schema failure: neither notes nor highlights.
        const QString emptyRelease = writeFile(dir, QStringLiteral("empty_release.json"), QByteArrayLiteral(R"({
            "releases": [{
                "version": "1.0.0",
                "date": "2026-01-01"
            }]
        })"));
        QVERIFY(loadReleaseNotes(emptyRelease).failed);

        // Schema failure: unknown note kind.
        const QString badNoteKind = writeFile(dir, QStringLiteral("bad_note.json"), QByteArrayLiteral(R"({
            "releases": [{
                "version": "1.0.0",
                "date": "2026-01-01",
                "notes": [{ "kind": "warning", "paragraphs": ["Oops"] }]
            }]
        })"));
        QVERIFY(loadReleaseNotes(badNoteKind).failed);

        // Schema failure: invalid date format.
        const QString badDate = writeFile(dir, QStringLiteral("bad_date.json"), QByteArrayLiteral(R"({
            "releases": [{
                "version": "1.0.0",
                "date": "not-a-date",
                "highlights": ["New: Something"]
            }]
        })"));
        QVERIFY(loadReleaseNotes(badDate).failed);

        // Oversized release notes file (> kMaxJsonFileBytes) fails closed.
        QByteArray oversized(kMaxJsonFileBytes + 64, ' ');
        oversized.replace(0, 2, "{}");
        const QString bigPath = writeFile(dir, QStringLiteral("oversized.json"), oversized);
        const auto bigRes = loadReleaseNotes(bigPath);
        QVERIFY(bigRes.failed);
        QVERIFY(bigRes.releases.isEmpty());
    }

    void formatsVariantListWithBaselineAndAppName()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString filePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());
        const auto loaded = loadReleaseNotes(filePath, QStringLiteral("1.2.0"));
        QVERIFY(!loaded.failed);

        const QVariantList formatted =
            releaseNotesToVariantList(loaded.releases, QStringLiteral("1.0.0"), QStringLiteral("Example App"));
        QCOMPARE(formatted.size(), 3);

        const QVariantMap first = formatted.at(0).toMap();
        QCOMPARE(first.value(QStringLiteral("version")).toString(), QStringLiteral("1.2.0"));
        QCOMPARE(first.value(QStringLiteral("date")).toString(), QStringLiteral("2026-03-20"));
        QCOMPARE(first.value(QStringLiteral("name")).toString(), QStringLiteral("Example App"));
        QCOMPARE(first.value(QStringLiteral("unseen")).toBool(), true);
        QVERIFY(first.contains(QStringLiteral("notes")));
        QCOMPARE(first.value(QStringLiteral("highlights")).toStringList().size(), 3);

        const QVariantMap second = formatted.at(1).toMap();
        QCOMPARE(second.value(QStringLiteral("version")).toString(), QStringLiteral("1.1.0"));
        QCOMPARE(second.value(QStringLiteral("unseen")).toBool(), true);

        const QVariantMap third = formatted.at(2).toMap();
        QCOMPARE(third.value(QStringLiteral("version")).toString(), QStringLiteral("1.0.0"));
        QCOMPARE(third.value(QStringLiteral("unseen")).toBool(), false);
        QVERIFY(!third.contains(QStringLiteral("notes")));

        // Empty appName omits "name", empty baseline marks nothing unseen.
        const QVariantList noAppNoBaseline = releaseNotesToVariantList(loaded.releases, QString());
        QVERIFY(!noAppNoBaseline.at(0).toMap().contains(QStringLiteral("name")));
        QCOMPARE(noAppNoBaseline.at(0).toMap().value(QStringLiteral("unseen")).toBool(), false);
    }

    void storeFreshInstallSeedsSilentlyWithSecurePermissions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString releasePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());
        const QString statePath = dir.filePath(QStringLiteral("state/example/whatsnew.json"));

        ReleaseNotesStore store({
            .stateFilePath = statePath,
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.2.0"),
            .appName = QStringLiteral("Example"),
        });

        QVERIFY(!store.failed());
        QCOMPARE(store.latestVersion(), QStringLiteral("1.2.0"));
        QCOMPARE(store.lastSeenVersion(), QStringLiteral("1.2.0"));
        QCOMPARE(store.lastNotifiedVersion(), QStringLiteral("1.2.0"));
        QVERIFY(!store.hasUnseen());
        QCOMPARE(store.unseenCount(), 0);
        QVERIFY(store.takeStartupToast().isEmpty());

        const QVariantList formatted = store.releases();
        QCOMPARE(formatted.size(), 3);
        for (const QVariant& item : formatted) {
            QCOMPARE(item.toMap().value(QStringLiteral("unseen")).toBool(), false);
        }

        // State file exists with 0600 permissions and valid JSON.
        // Newly created parent directories carry 0700 permissions.
        const QFileDevice::Permissions dirPerms = QFileInfo(QFileInfo(statePath).absolutePath()).permissions();
        QVERIFY(dirPerms & QFileDevice::ReadOwner);
        QVERIFY(dirPerms & QFileDevice::WriteOwner);
        QVERIFY(dirPerms & QFileDevice::ExeOwner);
        QVERIFY(!(dirPerms
                  & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup | QFileDevice::ReadOther
                     | QFileDevice::WriteOther | QFileDevice::ExeOther)));

        const QFileDevice::Permissions outerPerms = QFileInfo(dir.filePath(QStringLiteral("state"))).permissions();
        QVERIFY(outerPerms & QFileDevice::ReadOwner);
        QVERIFY(outerPerms & QFileDevice::WriteOwner);
        QVERIFY(outerPerms & QFileDevice::ExeOwner);
        QVERIFY(!(outerPerms
                  & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup | QFileDevice::ReadOther
                     | QFileDevice::WriteOther | QFileDevice::ExeOther)));

        QFile stateFile(statePath);
        QVERIFY(stateFile.exists());
        const QFileDevice::Permissions filePerms = stateFile.permissions();
        QVERIFY(filePerms & QFileDevice::ReadOwner);
        QVERIFY(filePerms & QFileDevice::WriteOwner);
        QVERIFY(
            !(filePerms
              & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)));

        QVERIFY(stateFile.open(QIODevice::ReadOnly));
        const QJsonObject obj = QJsonDocument::fromJson(stateFile.readAll()).object();
        QCOMPARE(obj.value(QLatin1String("lastSeenVersion")).toString(), QStringLiteral("1.2.0"));
        QCOMPARE(obj.value(QLatin1String("lastNotifiedVersion")).toString(), QStringLiteral("1.2.0"));
    }

    void storeLegacySeedAndUpgradeToastAndMarkSeen()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString releasePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());
        const QString statePath = dir.filePath(QStringLiteral("state/whatsnew.json"));

        ReleaseNotesStore store({
            .stateFilePath = statePath,
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.2.0"),
            .appName = QStringLiteral("Example"),
            .legacySeedVersion = QStringLiteral("1.0.0"),
        });

        QVERIFY(!store.failed());
        QCOMPARE(store.lastSeenVersion(), QStringLiteral("1.0.0"));
        QCOMPARE(store.lastNotifiedVersion(), QStringLiteral("1.0.0"));
        QVERIFY(store.hasUnseen());
        QCOMPARE(store.unseenCount(), 2);

        // Startup toast fires once per version and persists lastNotifiedVersion.
        QCOMPARE(store.takeStartupToast(), QStringLiteral("1.2.0"));
        QCOMPARE(store.lastNotifiedVersion(), QStringLiteral("1.2.0"));
        QVERIFY(store.takeStartupToast().isEmpty());
        QVERIFY(store.hasUnseen());

        // A second store reading the persisted state also suppresses the repeat toast.
        {
            ReleaseNotesStore second({
                .stateFilePath = statePath,
                .releaseFilePath = releasePath,
                .appVersion = QStringLiteral("1.2.0"),
            });
            QVERIFY(second.hasUnseen());
            QVERIFY(second.takeStartupToast().isEmpty());
        }

        // releasesSince keeps historical baseline marks even after markSeen().
        const QString baseline = store.lastSeenVersion();
        QSignalSpy spy(&store, &ReleaseNotesStore::unseenChanged);
        store.markSeen();
        QCOMPARE(spy.count(), 1);
        QVERIFY(!store.hasUnseen());
        QCOMPARE(store.unseenCount(), 0);
        QCOMPARE(store.lastSeenVersion(), QStringLiteral("1.2.0"));

        // Calling markSeen() again is a no-op with no signal.
        store.markSeen();
        QCOMPARE(spy.count(), 1);

        const QVariantList sinceBaseline = store.releasesSince(baseline);
        QCOMPARE(sinceBaseline.at(0).toMap().value(QStringLiteral("unseen")).toBool(), true);
        QCOMPARE(sinceBaseline.at(1).toMap().value(QStringLiteral("unseen")).toBool(), true);
        QCOMPARE(sinceBaseline.at(2).toMap().value(QStringLiteral("unseen")).toBool(), false);
    }

    void storeReloadStateSyncsExternalWrites()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString releasePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());
        const QString statePath = dir.filePath(QStringLiteral("state/whatsnew.json"));

        ReleaseNotesStore appStore({
            .stateFilePath = statePath,
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.2.0"),
            .legacySeedVersion = QStringLiteral("1.0.0"),
        });
        ReleaseNotesStore hostStore({
            .stateFilePath = statePath,
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.2.0"),
        });

        QVERIFY(appStore.hasUnseen());
        QVERIFY(hostStore.hasUnseen());

        QSignalSpy spy(&appStore, &ReleaseNotesStore::unseenChanged);
        // Unchanged reload emits nothing.
        appStore.reloadState();
        QCOMPARE(spy.count(), 0);

        // External store marks seen. appStore reloads and updates.
        hostStore.markSeen();
        appStore.reloadState();
        QCOMPARE(spy.count(), 1);
        QVERIFY(!appStore.hasUnseen());
        QCOMPARE(appStore.unseenCount(), 0);
        QCOMPARE(appStore.lastSeenVersion(), QStringLiteral("1.2.0"));

        // Subsequent unchanged reload emits nothing.
        appStore.reloadState();
        QCOMPARE(spy.count(), 1);
    }

    void storePrereleaseToFinalUpgradeAndNonDowngrade()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString releasePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());

        // Pre-release to final upgrade: 1.0.0-rc1 -> 1.0.0 triggers unseen and toast.
        const QString preStatePath = dir.filePath(QStringLiteral("pre/whatsnew.json"));
        ReleaseNotesStore preStore({
            .stateFilePath = preStatePath,
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.0.0"),
            .legacySeedVersion = QStringLiteral("1.0.0-rc1"),
        });
        QVERIFY(!preStore.failed());
        QVERIFY(preStore.hasUnseen());
        QCOMPARE(preStore.unseenCount(), 1);
        QCOMPARE(preStore.takeStartupToast(), QStringLiteral("1.0.0"));

        // markSeen() must never downgrade a higher recorded version on disk.
        const QString higherStatePath = dir.filePath(QStringLiteral("higher/whatsnew.json"));
        const QString written =
            writeFile(dir, QStringLiteral("higher/whatsnew.json"),
                      QByteArrayLiteral(R"({"lastSeenVersion":"2.0.0","lastNotifiedVersion":"2.0.0"})"));
        QCOMPARE(written, higherStatePath);

        ReleaseNotesStore downgradeStore({
            .stateFilePath = higherStatePath,
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.2.0"),
        });
        QVERIFY(!downgradeStore.failed());
        QVERIFY(!downgradeStore.hasUnseen());
        QCOMPARE(downgradeStore.lastSeenVersion(), QStringLiteral("2.0.0"));
        QCOMPARE(downgradeStore.lastNotifiedVersion(), QStringLiteral("2.0.0"));

        QSignalSpy spy(&downgradeStore, &ReleaseNotesStore::unseenChanged);
        downgradeStore.markSeen();
        QCOMPARE(spy.count(), 0);
        QCOMPARE(downgradeStore.lastSeenVersion(), QStringLiteral("2.0.0"));
        QCOMPARE(downgradeStore.lastNotifiedVersion(), QStringLiteral("2.0.0"));

        QFile diskFile(higherStatePath);
        QVERIFY(diskFile.open(QIODevice::ReadOnly));
        const QJsonObject diskObj = QJsonDocument::fromJson(diskFile.readAll()).object();
        QCOMPARE(diskObj.value(QLatin1String("lastSeenVersion")).toString(), QStringLiteral("2.0.0"));
        QCOMPARE(diskObj.value(QLatin1String("lastNotifiedVersion")).toString(), QStringLiteral("2.0.0"));
    }

    void storeHandlesCorruptAndOversizedStateFiles()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString releasePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());

        // Corrupt state file does not crash and does not mark all history unseen.
        const QString corruptState = writeFile(dir, QStringLiteral("corrupt/whatsnew.json"), QByteArrayLiteral("{bad"));
        {
            ReleaseNotesStore store({
                .stateFilePath = corruptState,
                .releaseFilePath = releasePath,
                .appVersion = QStringLiteral("1.2.0"),
            });
            QVERIFY(!store.failed());
            QVERIFY(store.lastSeenVersion().isEmpty());
            QVERIFY(!store.hasUnseen());
            QCOMPARE(store.unseenCount(), 0);
        }

        // Oversized state file (> 64 KiB) is ignored safely without crashing.
        QByteArray hugeState(70 * 1024, ' ');
        hugeState.replace(0, 2, "{}");
        const QString hugePath = writeFile(dir, QStringLiteral("huge/whatsnew.json"), hugeState);
        {
            ReleaseNotesStore store({
                .stateFilePath = hugePath,
                .releaseFilePath = releasePath,
                .appVersion = QStringLiteral("1.2.0"),
            });
            QVERIFY(!store.failed());
            QVERIFY(store.lastSeenVersion().isEmpty());
            QVERIFY(!store.hasUnseen());
        }
    }

    void storeHandlesReadOnlyStateDirectoryGracefully()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString releasePath = writeFile(dir, QStringLiteral("whatsnew.json"), sampleReleasesJson());
        const QString roDir = dir.filePath(QStringLiteral("readonly"));
        QVERIFY(QDir().mkpath(roDir));
        QVERIFY(QFile::setPermissions(roDir, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const auto restorePerms = qScopeGuard([&] {
            QFile::setPermissions(roDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        });

        // On non-root Linux, writing inside a 0500 dir fails. The store keeps in-memory state cleanly.
        ReleaseNotesStore store({
            .stateFilePath = roDir + QStringLiteral("/whatsnew.json"),
            .releaseFilePath = releasePath,
            .appVersion = QStringLiteral("1.2.0"),
        });
        QVERIFY(!store.failed());
        QCOMPARE(store.lastSeenVersion(), QStringLiteral("1.2.0"));
        QVERIFY(!store.hasUnseen());
    }
};

QTEST_GUILESS_MAIN(TestReleaseNotes)
#include "test_releasenotes.moc"
