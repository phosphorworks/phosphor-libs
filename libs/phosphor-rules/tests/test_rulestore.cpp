// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

/**
 * @file test_rulestore.cpp
 * @brief Library-level unit tests for RuleStore.
 *
 * The daemon-side test of the app covers
 * round-trip persistence and the basic mutation API. This library-level test
 * pins the contract additions that test does not exercise:
 *   - missing / malformed file load → empty set,
 *   - atomic-save round-trip,
 *   - rule-set revision monotonicity through the store's mutators,
 *   - no-op mutators do not emit rulesChanged,
 *   - save-failure propagation — a mutator returns false when the persist
 *     fails (parent path made un-writable).
 */

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <atomic>
#include <thread>
#include <unistd.h>
#include <vector>

#include "RuleTestHelpers.h"

#include <PhosphorRules/Rule.h>
#include <PhosphorRules/RuleSet.h>
#include <PhosphorRules/RuleStore.h>

using namespace PhosphorRules;

class TestRuleStore : public QObject
{
    Q_OBJECT

private:
    static QString storePathIn(const QTemporaryDir& dir)
    {
        return dir.path() + QStringLiteral("/rules.json");
    }

    static Rule makeRule(const QString& screenId)
    {
        // A distinct screenId yields a distinct context tuple AND a distinct
        // deterministic id.
        return TestHelpers::screenRule(screenId);
    }

    static void writeRaw(const QTemporaryDir& dir, const QString& json)
    {
        QFile f(storePathIn(dir));
        QVERIFY(f.open(QIODevice::WriteOnly));
        const QByteArray payload = json.toUtf8();
        QCOMPARE(f.write(payload), static_cast<qint64>(payload.size()));
        f.close();
    }

    /// True if a sentinel file can be created in @p dirPath — i.e. the
    /// directory is still writable. Some CI filesystems ignore POSIX mode
    /// bits, so a `setPermissions` read-only request can silently no-op;
    /// the save-failure tests probe with this to skip rather than mislead.
    static bool directoryIsWritable(const QString& dirPath)
    {
        const QString sentinel = dirPath + QStringLiteral("/.writability-probe");
        QFile probe(sentinel);
        if (!probe.open(QIODevice::WriteOnly)) {
            return false;
        }
        probe.close();
        QFile::remove(sentinel);
        return true;
    }

private Q_SLOTS:
    void initTestCase()
    {
        TestVocabulary::registerTestVocabulary();
    }

    // Each test owns a local QTemporaryDir — the store's own file plus any
    // QSaveFile scratch artifact a save-failure test leaks are all confined
    // to that dir and discarded when it goes out of scope, so the
    // directory-content assertion in testAtomicSave_roundTrips is not
    // order-dependent on prior slots.

    // ─── Load robustness ──────────────────────────────────────────────────

    void testMissingFile_loadsEmpty()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        QCOMPARE(store.count(), 0);
        QVERIFY(store.ruleSet().isEmpty());
    }

    void testMalformedFile_loadsEmpty()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeRaw(dir, QStringLiteral("{ not valid json"));
        RuleStore store(storePathIn(dir));
        QCOMPARE(store.count(), 0);
    }

    void testWrongVersion_loadsEmpty()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeRaw(dir, QStringLiteral("{\"_version\":1,\"rules\":[]}"));
        RuleStore store(storePathIn(dir));
        QCOMPARE(store.count(), 0);
    }

    // ─── Atomic save round-trip ───────────────────────────────────────────

    void testAtomicSave_roundTrips()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule a = makeRule(QStringLiteral("DP-1"));
        {
            RuleStore store(storePathIn(dir));
            QVERIFY(store.addRule(a));
        }
        // A fresh store reading the same file sees the rule intact.
        RuleStore reloaded(storePathIn(dir));
        QCOMPARE(reloaded.count(), 1);
        QVERIFY(reloaded.contains(a.id));

        // Atomicity check: a successful QSaveFile commit leaves no temporary
        // scratch file behind in the directory — only the final store file.
        const QStringList entries = QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name);
        QCOMPARE(entries, QStringList{QStringLiteral("rules.json")});
    }

    // ─── Revision monotonicity ────────────────────────────────────────────

    void testRevision_monotonicAcrossMutations()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        const quint64 r0 = store.ruleSet().revision();

        const Rule a = makeRule(QStringLiteral("DP-1"));
        QVERIFY(store.addRule(a));
        const quint64 r1 = store.ruleSet().revision();
        QVERIFY(r1 > r0);

        QVERIFY(store.setRulePriority(a.id, 555));
        const quint64 r2 = store.ruleSet().revision();
        QVERIFY(r2 > r1);

        QVERIFY(store.removeRule(a.id));
        QVERIFY(store.ruleSet().revision() > r2);
    }

    void testRevision_noOpMutatorDoesNotBump()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        Rule a = makeRule(QStringLiteral("DP-1"));
        a.enabled = true;
        QVERIFY(store.addRule(a));
        const quint64 rev = store.ruleSet().revision();

        // A no-op enabled change must not bump the revision.
        QVERIFY(store.setRuleEnabled(a.id, true));
        QCOMPARE(store.ruleSet().revision(), rev);

        // A no-op priority change likewise.
        QVERIFY(store.setRulePriority(a.id, a.priority));
        QCOMPARE(store.ruleSet().revision(), rev);
    }

    // ─── No-op mutators do not emit ───────────────────────────────────────

    void testSetAllRules_noOpDoesNotEmit()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        const Rule a = makeRule(QStringLiteral("DP-1"));
        QVERIFY(store.addRule(a));

        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(spy.isValid());

        // Replacing the set with an identical list is a no-op — no emit.
        QVERIFY(store.setAllRules(QList<Rule>{a}));
        QCOMPARE(spy.count(), 0);

        // A genuinely different list does emit.
        QVERIFY(store.setAllRules(QList<Rule>{makeRule(QStringLiteral("HDMI-1"))}));
        QCOMPARE(spy.count(), 1);
        // The emit carries `persisted=true` on a successful save. Pinning the
        // bool here protects the Pass-1 signal-signature change — consumers
        // (the effect's debounce) key off it to distinguish a confirmed save
        // from an in-memory-only mutation.
        QCOMPARE(spy.takeFirst().at(0).toBool(), true);
    }

    void testSetAllRules_noOpLeavesFileUntouched()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        const Rule a = makeRule(QStringLiteral("DP-1"));
        QVERIFY(store.addRule(a));

        // Snapshot the persisted bytes. mtime equality is unreliable at
        // coarse filesystem timestamp resolution, so assert the file content
        // is byte-identical instead — a no-op setAllRules must not rewrite it.
        auto readFile = [&dir]() -> QByteArray {
            QFile f(storePathIn(dir));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const QByteArray before = readFile();
        QVERIFY(!before.isEmpty());

        // A no-op setAllRules must not rewrite the file.
        QVERIFY(store.setAllRules(QList<Rule>{a}));
        QCOMPARE(readFile(), before);
    }

    // ─── Save-failure propagation ─────────────────────────────────────────

    void testAddRule_propagatesSaveFailure()
    {
        // root bypasses directory write permissions, so the read-only-dir
        // trick cannot provoke a save failure when the suite runs as root
        // (the project's Docker CI does). Skip rather than report a spurious
        // failure.
        if (::geteuid() == 0) {
            QSKIP("save-failure test requires a non-root uid");
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        // Make the store directory read-only so the QSaveFile temp-write +
        // rename inside save() fails. The in-memory mutation still succeeds,
        // so addRule must return false to signal the file is now stale.
        QVERIFY(QFile::setPermissions(dir.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        // Some CI filesystems ignore POSIX mode bits — verify the directory
        // actually became read-only, else the test would silently mislead.
        if (directoryIsWritable(dir.path())) {
            QFile::setPermissions(dir.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            QSKIP("filesystem ignores read-only directory permissions");
        }

        const Rule a = makeRule(QStringLiteral("DP-1"));
        const bool ok = store.addRule(a);

        // Restore permissions before any assertion can abort the test — also
        // required so the QTemporaryDir can clean itself up on destruction.
        QVERIFY(QFile::setPermissions(dir.path(),
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        QVERIFY2(!ok, "addRule must return false when the persist fails");
        // The in-memory set still reflects the requested change.
        QCOMPARE(store.count(), 1);
        QVERIFY(store.contains(a.id));
    }

    void testSetAllRules_propagatesSaveFailure()
    {
        // root bypasses directory write permissions — see
        // testAddRule_propagatesSaveFailure.
        if (::geteuid() == 0) {
            QSKIP("save-failure test requires a non-root uid");
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        QVERIFY(QFile::setPermissions(dir.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        // Some CI filesystems ignore POSIX mode bits — see
        // testAddRule_propagatesSaveFailure.
        if (directoryIsWritable(dir.path())) {
            QFile::setPermissions(dir.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            QSKIP("filesystem ignores read-only directory permissions");
        }

        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(spy.isValid());

        const bool ok = store.setAllRules(QList<Rule>{makeRule(QStringLiteral("DP-1"))});

        // Restore permissions — also required for QTemporaryDir cleanup.
        QVERIFY(QFile::setPermissions(dir.path(),
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        QVERIFY2(!ok, "setAllRules must return false when the persist fails");
        QCOMPARE(store.count(), 1);
        // The save-failure emission carries `persisted=false`. This is the
        // signal-channel contract for the Pass-1 refactor: the in-memory set
        // changed (so the signal fires) but the on-disk state did NOT, so
        // consumers must not trust the broadcast as a "persisted state moved"
        // notification. Pinning the false here documents and protects the
        // partial-failure semantic.
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toBool(), false);
    }

    /// The same rules again after a refused save must not answer that they are
    /// saved.
    void refusedSave_theSameRulesAgain()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule first = makeRule(QStringLiteral("DP-1"));
        const Rule second = makeRule(QStringLiteral("DP-2"));
        RuleStore store(storePathIn(dir));
        QVERIFY(store.addRule(first));
        QSignalSpy spy(&store, &RuleStore::rulesChanged);

        const QString corrupt = QStringLiteral("{ broken user edit");
        writeRaw(dir, corrupt);
        QVERIFY(!store.setAllRules({first, second}));
        QVERIFY(!store.setAllRules({first, second}));
        QVERIFY(!store.setRuleEnabled(second.id, second.enabled));
        QVERIFY(!store.setRulePriority(second.id, second.priority));
        // Only the change of the rules in memory.
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), false);
        QFile check(storePathIn(dir));
        QVERIFY(check.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(check.readAll()), corrupt);
        check.close();

        // Without the broken file, the same rules are written.
        QVERIFY(check.remove());
        store.load();
        QVERIFY(store.setAllRules({first, second}));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.at(1).at(0).toBool(), true);
        QCOMPARE(RuleStore(storePathIn(dir)).count(), 2);
        QVERIFY(store.setAllRules({first, second}));
        QCOMPARE(spy.count(), 2);
    }

    void brokenFile_theSameRulesAgain_data()
    {
        QTest::addColumn<QString>("content");
        QTest::addColumn<bool>("load");
        for (const bool load : {true, false}) {
            const char* const when = load ? "loaded" : "not loaded";
            QTest::addRow("broken, %s", when) << QStringLiteral("{ broken user edit") << load;
            QTest::addRow("blank, %s", when) << QStringLiteral(" ") << load;
            QTest::addRow("missing, %s", when) << QString() << load;
        }
    }

    /// The file changes after a good save, and then the same rules come again.
    void brokenFile_theSameRulesAgain()
    {
        QFETCH(QString, content);
        QFETCH(bool, load);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule first = makeRule(QStringLiteral("DP-1"));
        RuleStore store(storePathIn(dir));
        QVERIFY(store.addRule(first));
        if (content.isEmpty()) {
            QVERIFY(QFile::remove(storePathIn(dir)));
        } else {
            writeRaw(dir, content);
        }
        if (load) {
            store.load();
        }
        // A missing file is written again, and a broken one is not.
        QCOMPARE(store.setAllRules({first}), content.isEmpty());
        QCOMPARE(RuleStore(storePathIn(dir)).count(), content.isEmpty() ? 1 : 0);
    }

    /// An empty store needs no file.
    void noRules_noFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RuleStore store(storePathIn(dir));
        QVERIFY(store.setAllRules({}));
        QVERIFY(!QFile::exists(storePathIn(dir)));
    }

    /// save() does not emit, so the next call with the same rules says that
    /// the file has them.
    void refusedSave_thenADirectSave()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule first = makeRule(QStringLiteral("DP-1"));
        const Rule second = makeRule(QStringLiteral("DP-2"));
        RuleStore store(storePathIn(dir));
        QVERIFY(store.addRule(first));
        writeRaw(dir, QStringLiteral("{ broken user edit"));
        QVERIFY(!store.addRule(second));
        QVERIFY(QFile::remove(storePathIn(dir)));
        store.load();
        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(store.save());
        QCOMPARE(spy.count(), 0);
        QVERIFY(store.setAllRules({first, second}));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), true);
    }

    /// A commit that finds an empty file changes nothing either.
    void commitAllRules_blankFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule first = makeRule(QStringLiteral("DP-1"));
        RuleStore store(storePathIn(dir));
        QVERIFY(store.addRule(first));
        writeRaw(dir, QStringLiteral(" "));
        QVERIFY(!store.commitAllRules({makeRule(QStringLiteral("DP-2"))}));
        QCOMPARE(store.ruleSet().rules(), QList<Rule>{first});
        QVERIFY(!store.setAllRules({first}));
    }

    /// The user puts the refused rules into the file by hand.
    void refusedSave_theFileGetsTheRules()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule first = makeRule(QStringLiteral("DP-1"));
        const Rule second = makeRule(QStringLiteral("DP-2"));
        RuleStore store(storePathIn(dir));
        QVERIFY(store.addRule(first));
        writeRaw(dir, QStringLiteral("{ broken user edit"));
        QVERIFY(!store.addRule(second));
        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(store.ruleSet().saveToFile(storePathIn(dir)));
        store.load();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), true);
        store.load();
        QCOMPARE(spy.count(), 1);
    }

    void commitAllRules_allOrNothing()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const Rule first = makeRule(QStringLiteral("DP-1"));
        const Rule second = makeRule(QStringLiteral("DP-2"));
        RuleStore store(storePathIn(dir));
        QVERIFY(store.addRule(first));
        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        const quint64 revision = store.ruleSet().revision();

        writeRaw(dir, QStringLiteral("{ broken user edit"));
        QVERIFY(!store.commitAllRules({second}));
        QCOMPARE(store.ruleSet().rules(), QList<Rule>{first});
        QCOMPARE(store.ruleSet().revision(), revision);
        QCOMPARE(spy.count(), 0);
        // The file does not have the old rules either.
        QVERIFY(!store.setAllRules({first}));

        // Another writer adds a rule. The commit keeps it in the file.
        const Rule other = makeRule(QStringLiteral("DP-3"));
        RuleSet repaired;
        repaired.setRules({first});
        QVERIFY(repaired.saveToFile(storePathIn(dir)));
        store.load();
        repaired.setRules({first, other});
        QVERIFY(repaired.saveToFile(storePathIn(dir)));
        QVERIFY(store.commitAllRules({second}));
        QCOMPARE(store.ruleSet().rules(), QList<Rule>{second});
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), true);
        const RuleStore stored(storePathIn(dir));
        QCOMPARE(stored.count(), 2);
        QVERIFY(stored.contains(second.id));
        QVERIFY(stored.contains(other.id));
        QVERIFY(store.commitAllRules({second}));
        QCOMPARE(spy.count(), 1);
    }

    // ─── Multi-writer 3-way merge by rule ID ──────────────────────────────

    void testMultiWriter_preservesConcurrentAddEditAndDelete()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        Rule r1 = makeRule(QStringLiteral("DP-1"));
        r1.priority = 10;
        Rule r2 = makeRule(QStringLiteral("DP-2"));
        r2.priority = 20;
        {
            RuleStore seed(path);
            QVERIFY(seed.setAllRules({r1, r2}));
        }

        // Two independent stores (simulating daemon + settings process) both
        // load the same initial rules.json snapshot.
        RuleStore writerA(path);
        RuleStore writerB(path);
        QCOMPARE(writerA.count(), 2);
        QCOMPARE(writerB.count(), 2);

        // Writer A updates r1's priority and adds a new rule r3.
        const Rule r3 = makeRule(QStringLiteral("HDMI-1"));
        QVERIFY(writerA.setRulePriority(r1.id, 99));
        QVERIFY(writerA.addRule(r3));

        // Without reloading, Writer B deletes r2 and adds r4.
        const Rule r4 = makeRule(QStringLiteral("eDP-1"));
        QVERIFY(writerB.removeRule(r2.id));
        QVERIFY(writerB.addRule(r4));

        // Reloading from disk must see:
        // - r1 with Writer A's updated priority (99)
        // - r2 removed (Writer B's deletion applied)
        // - r3 preserved (Writer A's addition kept across BOTH of Writer B's saves)
        // - r4 added (Writer B's addition applied)
        RuleStore verify(path);
        QCOMPARE(verify.count(), 3);
        const auto loadedR1 = verify.ruleSet().ruleById(r1.id);
        QVERIFY(loadedR1.has_value());
        QCOMPARE(loadedR1->priority, 99);
        QVERIFY(!verify.contains(r2.id));
        QVERIFY(verify.contains(r3.id));
        QVERIFY(verify.contains(r4.id));
    }

    void testMultiWriter_disjointRuleUpdatesPreserved()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        Rule r1 = makeRule(QStringLiteral("DP-1"));
        r1.priority = 10;
        Rule r2 = makeRule(QStringLiteral("DP-2"));
        r2.priority = 20;
        {
            RuleStore seed(path);
            QVERIFY(seed.setAllRules({r1, r2}));
        }

        RuleStore writerA(path);
        RuleStore writerB(path);

        // Writer A updates r1, and Writer B updates r2 without reloading.
        QVERIFY(writerA.setRulePriority(r1.id, 111));
        QVERIFY(writerB.setRulePriority(r2.id, 222));

        RuleStore verify(path);
        QCOMPARE(verify.count(), 2);
        QCOMPARE(verify.ruleSet().ruleById(r1.id)->priority, 111);
        QCOMPARE(verify.ruleSet().ruleById(r2.id)->priority, 222);
    }

    void testMultiWriter_reorderPreservesConcurrentAddition()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        {
            RuleStore seed(path);
            QVERIFY(seed.setAllRules({r1, r2}));
        }

        RuleStore writerA(path);
        RuleStore writerB(path);

        // Writer A adds r3 while Writer B reorders [r1, r2] -> [r2, r1].
        const Rule r3 = makeRule(QStringLiteral("HDMI-1"));
        QVERIFY(writerA.addRule(r3));
        QVERIFY(writerB.setAllRules({r2, r1}));

        RuleStore verify(path);
        QCOMPARE(verify.count(), 3);
        QCOMPARE(verify.ruleSet().rules().at(0).id, r2.id);
        QCOMPARE(verify.ruleSet().rules().at(1).id, r1.id);
        QCOMPARE(verify.ruleSet().rules().at(2).id, r3.id);
    }

    void testMultiWriter_preservesUnknownTopLevelJsonFields()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        QJsonObject seedObj;
        seedObj.insert(QStringLiteral("_version"), RuleSet::SchemaVersion);
        seedObj.insert(QStringLiteral("rules"), QJsonArray{r1.toJson()});
        seedObj.insert(QStringLiteral("x-user-note"), QStringLiteral("keep me"));
        seedObj.insert(QStringLiteral("x-meta"), QJsonObject{{QStringLiteral("flag"), true}});
        writeRaw(dir, QString::fromUtf8(QJsonDocument(seedObj).toJson(QJsonDocument::Indented)));

        RuleStore store(path);
        QCOMPARE(store.count(), 1);
        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        QVERIFY(store.addRule(r2));

        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject saved = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(saved.value(QStringLiteral("x-user-note")).toString(), QStringLiteral("keep me"));
        QCOMPARE(saved.value(QStringLiteral("x-meta")).toObject().value(QStringLiteral("flag")).toBool(), true);
        QCOMPARE(saved.value(QStringLiteral("rules")).toArray().size(), 2);
    }

    void testMultiWriter_concurrentThreadsPreserveAllRules()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        constexpr int kPerThread = 15;
        std::atomic<bool> failed{false};

        auto runWriter = [&](const QString& prefix) {
            for (int i = 0; i < kPerThread; ++i) {
                RuleStore writer(path);
                if (writer.loadFailed()) {
                    failed.store(true);
                    return;
                }
                const Rule r = makeRule(prefix + QString::number(i));
                if (!writer.addRule(r)) {
                    failed.store(true);
                    return;
                }
            }
        };

        std::thread t1(runWriter, QStringLiteral("DP-A-"));
        std::thread t2(runWriter, QStringLiteral("DP-B-"));
        t1.join();
        t2.join();

        QVERIFY(!failed.load());
        RuleStore verify(path);
        QVERIFY(!verify.loadFailed());
        QCOMPARE(verify.count(), kPerThread * 2);
        QVERIFY(!QFile::exists(path + QStringLiteral(".lock")));
    }

    // ─── Truncation & corruption guards ───────────────────────────────────

    void testBlankTruncation_preservesPriorRulesAndRefusesSave()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        RuleStore store(path);
        QVERIFY(store.addRule(r1));
        QVERIFY(!store.loadFailed());
        QVERIFY(!store.blankFile());

        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(spy.isValid());

        // Editor truncates rules.json to 0 bytes mid-save.
        writeRaw(dir, QString());
        store.load();
        QVERIFY(store.blankFile());
        QVERIFY(store.loadFailed());
        QCOMPARE(store.count(), 1);
        QVERIFY(store.contains(r1.id));
        QCOMPARE(spy.count(), 0);

        // Saving while truncated must refuse so the mid-save file is untouched.
        QVERIFY(!store.save());
        QFile blankCheck(path);
        QVERIFY(blankCheck.open(QIODevice::ReadOnly));
        QVERIFY(blankCheck.readAll().isEmpty());
        blankCheck.close();

        // Valid rewrite clears loadFailed/blankFile and reloads the new rule.
        const Rule r2 = makeRule(QStringLiteral("HDMI-1"));
        RuleSet replacement;
        replacement.setRules({r1, r2});
        QVERIFY(replacement.saveToFile(path));

        store.load();
        QVERIFY(!store.blankFile());
        QVERIFY(!store.loadFailed());
        QCOMPARE(store.count(), 2);
        QCOMPARE(spy.count(), 1);

        // Saves succeed again once valid JSON returned.
        QVERIFY(store.addRule(makeRule(QStringLiteral("eDP-1"))));
        QCOMPARE(store.count(), 3);
    }

    void testCorruptJson_preservesPriorRulesAndRefusesSave()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        RuleStore store(path);
        QVERIFY(store.addRule(r1));

        // File is corrupted on disk without calling load() first.
        const QString corrupt = QStringLiteral("{ broken user edit");
        writeRaw(dir, corrupt);

        // Save must detect the corrupt disk file under lock and refuse to overwrite it.
        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        QVERIFY(!store.addRule(r2));
        QVERIFY(store.loadFailed());

        QFile check(path);
        QVERIFY(check.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(check.readAll()), corrupt);
        check.close();

        // Reloading the corrupt file keeps the rules and stays in loadFailed.
        store.load();
        QVERIFY(store.loadFailed());
        QVERIFY(store.contains(r1.id));

        // Repairing the file and reloading clears the refusal.
        RuleSet repaired;
        repaired.setRules({r1});
        QVERIFY(repaired.saveToFile(path));
        store.load();
        QVERIFY(!store.loadFailed());
        QCOMPARE(store.count(), 1);
        QVERIFY(store.addRule(r2));
        QCOMPARE(store.count(), 2);
    }

    void testMultiWriter_desktopRenumberAndScreenRename_fieldLevelMerge()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        // Two rules initially targeting DP-1 (desktop 2) and DP-2 (desktop 3).
        Rule r1 = makeRule(QStringLiteral("DP-1"));
        r1.name = QStringLiteral("Work rule");
        r1.enabled = true;
        r1.priority = 50;
        r1.match = TestHelpers::contextMatch(QStringLiteral("DP-1"), 2, QString());

        Rule r2 = makeRule(QStringLiteral("DP-2"));
        r2.name = QStringLiteral("Media rule");
        r2.enabled = true;
        r2.priority = 30;
        r2.match = TestHelpers::contextMatch(QStringLiteral("DP-2"), 3, QString());

        {
            RuleStore seed(path);
            QVERIFY(seed.setAllRules({r1, r2}));
        }

        // Both writers load the same baseline.
        RuleStore daemon(path);
        RuleStore settings(path);

        // Daemon renumbers desktops (2 -> 1, 3 -> 2) and renames DP-1 -> DP-1-NEW
        // across BOTH rules, and adds a third rule.
        Rule r1Daemon = r1;
        r1Daemon.match = TestHelpers::contextMatch(QStringLiteral("DP-1-NEW"), 1, QString());
        Rule r2Daemon = r2;
        r2Daemon.match = TestHelpers::contextMatch(QStringLiteral("DP-2"), 2, QString());
        const Rule r3Daemon = makeRule(QStringLiteral("HDMI-1"));
        QVERIFY(daemon.setAllRules({r1Daemon, r2Daemon, r3Daemon}));

        // Without reloading, Settings updates r1's name, enabled flag, and
        // priority (same rule ID that daemon renumbered/renamed!) and leaves r2
        // untouched.
        Rule r1Settings = r1;
        r1Settings.name = QStringLiteral("Renamed by settings");
        r1Settings.enabled = false;
        r1Settings.priority = 75;
        QVERIFY(settings.updateRule(r1Settings));

        // Verify disk holds:
        // - r1 with Settings' name/enabled/priority AND Daemon's renumbered/renamed match!
        // - r2 with Daemon's renumbered match!
        // - r3 added by Daemon preserved!
        RuleStore verify(path);
        QCOMPARE(verify.count(), 3);

        const auto mergedR1 = verify.ruleSet().ruleById(r1.id);
        QVERIFY(mergedR1.has_value());
        QCOMPARE(mergedR1->name, QStringLiteral("Renamed by settings"));
        QCOMPARE(mergedR1->enabled, false);
        QCOMPARE(mergedR1->priority, 75);
        QCOMPARE(mergedR1->match, r1Daemon.match);
        QCOMPARE(mergedR1->actions, r1.actions);

        const auto mergedR2 = verify.ruleSet().ruleById(r2.id);
        QVERIFY(mergedR2.has_value());
        QCOMPARE(mergedR2->match, r2Daemon.match);
        QCOMPARE(mergedR2->name, QStringLiteral("Media rule"));

        QVERIFY(verify.contains(r3Daemon.id));
    }

    void testMissingFileOnReload_preservesAlreadyLoadedRules()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        RuleStore store(path);
        QVERIFY(store.addRule(r1));
        QCOMPARE(store.count(), 1);

        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(spy.isValid());

        // Temporarily remove rules.json and trigger reload: already-loaded
        // rules must NOT be wiped.
        QVERIFY(QFile::remove(path));
        store.load();
        QCOMPARE(store.count(), 1);
        QVERIFY(store.contains(r1.id));
        QCOMPARE(spy.count(), 0);

        // Adding a new rule recreates rules.json cleanly with BOTH rules.
        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        QVERIFY(store.addRule(r2));
        RuleStore verify(path);
        QCOMPARE(verify.count(), 2);
        QVERIFY(verify.contains(r1.id));
        QVERIFY(verify.contains(r2.id));
    }

    void testSingleWriter_prependPreservesInsertedOrder()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        RuleStore store(path);
        QVERIFY(store.setAllRules({r1, r2}));

        const Rule rNew = makeRule(QStringLiteral("HDMI-1"));
        QVERIFY(store.setAllRules({rNew, r1, r2}));

        RuleStore verify(path);
        QCOMPARE(verify.count(), 3);
        QCOMPARE(verify.ruleSet().rules().at(0).id, rNew.id);
        QCOMPARE(verify.ruleSet().rules().at(1).id, r1.id);
        QCOMPARE(verify.ruleSet().rules().at(2).id, r2.id);
    }

    void testMultiWriter_concurrentPrependPreservesInsertedOrderAndDiskAddition()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        {
            RuleStore seed(path);
            QVERIFY(seed.setAllRules({r1, r2}));
        }

        RuleStore writerA(path);
        RuleStore writerB(path);

        // Writer A appends rDisk while Writer B prepends rNew before [r1, r2].
        const Rule rDisk = makeRule(QStringLiteral("eDP-1"));
        QVERIFY(writerA.addRule(rDisk));

        const Rule rNew = makeRule(QStringLiteral("HDMI-1"));
        QVERIFY(writerB.setAllRules({rNew, r1, r2}));

        RuleStore verify(path);
        QCOMPARE(verify.count(), 4);
        QCOMPARE(verify.ruleSet().rules().at(0).id, rNew.id);
        QCOMPARE(verify.ruleSet().rules().at(1).id, r1.id);
        QCOMPARE(verify.ruleSet().rules().at(2).id, r2.id);
        QCOMPARE(verify.ruleSet().rules().at(3).id, rDisk.id);
    }

    void testMultiWriter_mintedIdRemapPreservedAcrossConcurrentEdit()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        Rule r1 = makeRule(QStringLiteral("DP-1"));
        Rule r2 = makeRule(QStringLiteral("DP-2"));
        r2.priority = 20;
        {
            RuleStore seed(path);
            QVERIFY(seed.setAllRules({r1, r2}));
        }

        RuleStore writerA(path);
        RuleStore writerB(path);

        // Writer A replaces r1 with a newly-minted ID (e.g., screen rename
        // regenerating deterministic IDs) while Writer B edits r2.
        const Rule r1Remapped = makeRule(QStringLiteral("DP-1-RENAMED"));
        QVERIFY(writerA.setAllRules({r1Remapped, r2}));

        QVERIFY(writerB.setRulePriority(r2.id, 88));

        RuleStore verify(path);
        QCOMPARE(verify.count(), 2);
        QVERIFY(!verify.contains(r1.id));
        QVERIFY(verify.contains(r1Remapped.id));
        QVERIFY(verify.contains(r2.id));
        QCOMPARE(verify.ruleSet().ruleById(r2.id)->priority, 88);
    }

    void testCorruptThenDeletedOnReload_clearsLoadFailedAndUnwedgesSaves()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        RuleStore store(path);
        QVERIFY(store.addRule(r1));

        writeRaw(dir, QStringLiteral("{ broken"));
        store.load();
        QVERIFY(store.loadFailed());
        QCOMPARE(store.count(), 1);
        QVERIFY(!store.save());

        QSignalSpy spy(&store, &RuleStore::rulesChanged);
        QVERIFY(spy.isValid());

        // Deleting the corrupt file and reloading clears loadFailed while
        // keeping the prior rules without emitting rulesChanged.
        QVERIFY(QFile::remove(path));
        store.load();
        QVERIFY(!store.loadFailed());
        QVERIFY(!store.blankFile());
        QCOMPARE(store.count(), 1);
        QCOMPARE(spy.count(), 0);

        const Rule r2 = makeRule(QStringLiteral("DP-2"));
        QVERIFY(store.addRule(r2));

        RuleStore verify(path);
        QCOMPARE(verify.count(), 2);
        QVERIFY(verify.contains(r1.id));
        QVERIFY(verify.contains(r2.id));
    }

    void testStartupCorruptThenBlankTruncation_staysLoadFailed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = storePathIn(dir);

        writeRaw(dir, QStringLiteral("{ corrupt at startup"));
        RuleStore store(path);
        QVERIFY(store.loadFailed());
        QCOMPARE(store.count(), 0);

        // Editor truncates the corrupt file to 0 bytes mid-save: loadFailed
        // must stay true so a save cannot clobber the editor's write.
        writeRaw(dir, QString());
        store.load();
        QVERIFY(store.blankFile());
        QVERIFY(store.loadFailed());
        QVERIFY(!store.save());

        // Writing valid JSON and reloading recovers cleanly.
        const Rule r1 = makeRule(QStringLiteral("DP-1"));
        RuleSet valid;
        valid.setRules({r1});
        QVERIFY(valid.saveToFile(path));

        store.load();
        QVERIFY(!store.blankFile());
        QVERIFY(!store.loadFailed());
        QCOMPARE(store.count(), 1);
        QVERIFY(store.contains(r1.id));
    }
};

QTEST_GUILESS_MAIN(TestRuleStore)
#include "test_rulestore.moc"
