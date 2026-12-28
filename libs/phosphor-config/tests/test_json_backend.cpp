// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/IGroupPathResolver.h>
#include <PhosphorConfig/JsonBackend.h>
#include <PhosphorConfig/Schema.h>
#include <PhosphorFsLoader/FileLock.h>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace PhosphorConfig::tests {

/// Resolver that captures every group name routing through it — exercises
/// the IGroupPathResolver plug-in hook without pulling in Phosphor.
class CapturingResolver : public IGroupPathResolver
{
public:
    std::optional<QStringList> toJsonPath(const QString& groupName) const override
    {
        if (groupName.startsWith(QStringLiteral("Screen:"))) {
            const QString id = groupName.mid(7);
            if (id.isEmpty()) {
                return QStringList{};
            }
            return QStringList{QStringLiteral("Screens"), id};
        }
        return std::nullopt;
    }

    QStringList reservedRootKeys() const override
    {
        return {QStringLiteral("Screens")};
    }

    QStringList enumerate(const QJsonObject& root) const override
    {
        QStringList out;
        const QJsonObject screens = root.value(QStringLiteral("Screens")).toObject();
        for (auto it = screens.constBegin(); it != screens.constEnd(); ++it) {
            out << QStringLiteral("Screen:") + it.key();
        }
        return out;
    }
};

class TestJsonBackend : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        m_tmp = std::make_unique<QTemporaryDir>();
        QVERIFY(m_tmp->isValid());
        m_path = m_tmp->filePath(QStringLiteral("config.json"));
    }

    void cleanup()
    {
        m_tmp.reset();
    }

    void emptyFile_returnsDefaults()
    {
        JsonBackend b(m_path);
        auto g = b.group(QStringLiteral("NoSuchGroup"));
        QCOMPARE(g->readInt(QStringLiteral("missing"), 42), 42);
        QCOMPARE(g->readString(QStringLiteral("missing"), QStringLiteral("d")), QStringLiteral("d"));
        QCOMPARE(g->readBool(QStringLiteral("missing"), true), true);
        QCOMPARE(g->readDouble(QStringLiteral("missing"), 3.14), 3.14);
    }

    void roundTrip_flatGroup()
    {
        {
            JsonBackend b(m_path);
            auto g = b.group(QStringLiteral("Window"));
            g->writeInt(QStringLiteral("Width"), 800);
            g->writeBool(QStringLiteral("Maximized"), true);
            g->writeString(QStringLiteral("Title"), QStringLiteral("PhosphorConfig"));
            g.reset();
            b.sync();
        }

        JsonBackend b(m_path);
        auto g = b.group(QStringLiteral("Window"));
        QCOMPARE(g->readInt(QStringLiteral("Width"), 0), 800);
        QCOMPARE(g->readBool(QStringLiteral("Maximized"), false), true);
        QCOMPARE(g->readString(QStringLiteral("Title")), QStringLiteral("PhosphorConfig"));
    }

    void roundTrip_dotPathGroup()
    {
        {
            JsonBackend b(m_path);
            auto g = b.group(QStringLiteral("Snapping.Behavior.ZoneSpan"));
            g->writeBool(QStringLiteral("Enabled"), true);
            g->writeInt(QStringLiteral("Modifier"), 2);
            g.reset();
            b.sync();
        }

        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        QVERIFY(root.contains(QStringLiteral("Snapping")));
        const QJsonObject zoneSpan = root.value(QStringLiteral("Snapping"))
                                         .toObject()
                                         .value(QStringLiteral("Behavior"))
                                         .toObject()
                                         .value(QStringLiteral("ZoneSpan"))
                                         .toObject();
        QCOMPARE(zoneSpan.value(QStringLiteral("Enabled")).toBool(), true);
        QCOMPARE(zoneSpan.value(QStringLiteral("Modifier")).toInt(), 2);
    }

    void resolver_routesGroupsToNestedPath()
    {
        auto resolver = std::make_shared<CapturingResolver>();

        {
            JsonBackend b(m_path);
            b.setPathResolver(resolver);
            auto g = b.group(QStringLiteral("Screen:DP-1"));
            g->writeInt(QStringLiteral("Width"), 2560);
            g.reset();
            b.sync();
        }

        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        QVERIFY(root.contains(QStringLiteral("Screens")));
        QCOMPARE(root.value(QStringLiteral("Screens"))
                     .toObject()
                     .value(QStringLiteral("DP-1"))
                     .toObject()
                     .value(QStringLiteral("Width"))
                     .toInt(),
                 2560);
    }

    void resolver_malformedGroupIsDroppedWithWarning()
    {
        auto resolver = std::make_shared<CapturingResolver>();
        JsonBackend b(m_path);
        b.setPathResolver(resolver);

        auto g = b.group(QStringLiteral("Screen:"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("refusing write to malformed group")));
        g->writeInt(QStringLiteral("x"), 1); // Should warn and no-op
    }

    void groupList_enumeratesDotPathsAndResolverGroups()
    {
        auto resolver = std::make_shared<CapturingResolver>();

        JsonBackend b(m_path);
        b.setPathResolver(resolver);
        {
            auto g = b.group(QStringLiteral("A.B"));
            g->writeInt(QStringLiteral("k"), 1);
        }
        {
            auto g = b.group(QStringLiteral("Screen:DP-1"));
            g->writeInt(QStringLiteral("k"), 1);
        }

        const auto groups = b.groupList();
        QVERIFY(groups.contains(QStringLiteral("A")));
        QVERIFY(groups.contains(QStringLiteral("A.B")));
        QVERIFY(groups.contains(QStringLiteral("Screen:DP-1")));
        // The resolver-reserved "Screens" root should NOT appear as a dot-path group.
        QVERIFY(!groups.contains(QStringLiteral("Screens")));
    }

    void versionStamp_freshInstall()
    {
        {
            JsonBackend b(m_path);
            b.setVersionStamp(QStringLiteral("_version"), 3);
            auto g = b.group(QStringLiteral("Something"));
            g->writeInt(QStringLiteral("k"), 1);
            g.reset();
            b.sync();
        }

        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(root.value(QStringLiteral("_version")).toInt(), 3);
    }

    void atomicWrite_exposedForExternalUse()
    {
        QJsonObject root;
        root[QStringLiteral("k")] = 42;
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, root));

        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject readBack = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(readBack.value(QStringLiteral("k")).toInt(), 42);
    }

    void concurrentGroup_writesAreRefusedOnSecondInstance()
    {
#ifdef QT_DEBUG
        // Debug build: the constructor asserts — skip the live-fight check
        // since Q_ASSERT_X aborts the test process before we can exercise it.
        // The release-mode safety net (refuseWrite) is exercised in the
        // RelWithDebInfo / Release package CI jobs.
        QSKIP("Skipping re-entrancy fight in debug builds (Q_ASSERT_X aborts)");
#else
        JsonBackend b(m_path);
        auto first = b.group(QStringLiteral("G"));
        first->writeInt(QStringLiteral("k"), 1);

        QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("refusing writes on group")));
        auto second = b.group(QStringLiteral("G"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("dropping writeInt")));
        second->writeInt(QStringLiteral("k"), 42); // dropped
        second.reset();
        // first's value must survive the dropped write.
        QCOMPARE(first->readInt(QStringLiteral("k"), 0), 1);
#endif
    }

    void writeString_storesVerbatim()
    {
        // writeString is always verbatim — no content-dependent reshape.
        // A string that happens to look like a JSON array survives the
        // round-trip as the literal text. Structured data takes a different
        // code path (writeJson) that stores natively.
        JsonBackend b(m_path);
        auto g = b.group(QStringLiteral("G"));
        const QString jsonLike = QStringLiteral("[1,2,3]");
        g->writeString(QStringLiteral("raw"), jsonLike);
        QCOMPARE(g->readString(QStringLiteral("raw")), jsonLike);
    }

    void writeJson_storesNativeArray()
    {
        JsonBackend b(m_path);
        {
            auto g = b.group(QStringLiteral("G"));
            QJsonArray arr;
            arr.append(1);
            arr.append(2);
            arr.append(3);
            g->writeJson(QStringLiteral("structured"), arr);
        }
        b.sync();

        // The value must be stored as a native JSON array on disk, not as
        // a quoted JSON string. External readers inspecting the file should
        // see the structure directly.
        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonValue stored = root.value(QStringLiteral("G")).toObject().value(QStringLiteral("structured"));
        QVERIFY(stored.isArray());
        QCOMPARE(stored.toArray().size(), 3);
    }

    void readJson_roundTripsNativeValue()
    {
        JsonBackend b(m_path);
        {
            auto g = b.group(QStringLiteral("G"));
            QJsonObject obj;
            obj[QLatin1String("k")] = QStringLiteral("v");
            g->writeJson(QStringLiteral("structured"), obj);
        }

        auto g = b.group(QStringLiteral("G"));
        const QJsonValue got = g->readJson(QStringLiteral("structured"));
        QVERIFY(got.isObject());
        QCOMPARE(got.toObject().value(QStringLiteral("k")).toString(), QStringLiteral("v"));
    }

    void sync_returnsFalseOnInvalidPath()
    {
        // Point the backend at an unwritable parent directory.
        JsonBackend b(QStringLiteral("/proc/1/no-write-here/config.json"));
        auto g = b.group(QStringLiteral("G"));
        g->writeInt(QStringLiteral("k"), 1);
        g.reset();
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(QStringLiteral("PhosphorConfig::JsonBackend: failed to")));
        QVERIFY(!b.sync());
    }

    void sync_preservesFilePermissions()
    {
        // QSaveFile commits via a rename to a fresh inode; without the
        // explicit perm restore in writeJsonAtomically, a user's chmod 600
        // would silently widen on every save.
        JsonBackend b(m_path);
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("k"), 1);
        }
        QVERIFY(b.sync());

        // Qt encodes both "Owner" (mapped to platform ACL) and "User" (file
        // owner's effective perms) bits; on Linux setPermissions writes both
        // sides of the pair for each bit, so the readback includes both.
        const QFile::Permissions tightened = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser;
        QVERIFY(QFile::setPermissions(m_path, tightened));
        QCOMPARE(QFile::permissions(m_path), tightened);

        // Next sync writes a new value and must preserve the tightened perms.
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("k"), 2);
        }
        QVERIFY(b.sync());
        QCOMPARE(QFile::permissions(m_path), tightened);
    }

    void keyList_returnsScalarLeavesOnly()
    {
        JsonBackend b(m_path);
        auto parent = b.group(QStringLiteral("Parent"));
        parent->writeInt(QStringLiteral("scalarA"), 1);
        parent->writeString(QStringLiteral("scalarB"), QStringLiteral("x"));
        parent.reset();

        // Create a sub-group so "Parent" now has both scalars and an object child.
        auto child = b.group(QStringLiteral("Parent.Child"));
        child->writeInt(QStringLiteral("inner"), 2);
        child.reset();

        auto parentAgain = b.group(QStringLiteral("Parent"));
        const QStringList keys = parentAgain->keyList();
        QVERIFY(keys.contains(QStringLiteral("scalarA")));
        QVERIFY(keys.contains(QStringLiteral("scalarB")));
        // Child is a sub-group, not a scalar key — must NOT appear.
        QVERIFY(!keys.contains(QStringLiteral("Child")));
    }

    void hasKey_reportsJsonObjectValues()
    {
        // Schema-declared keys that hold structured values (QVariantMap,
        // trigger lists written as JSON objects, etc.) land as JSON object
        // nodes on disk. hasKey() must report them — otherwise Store::write's
        // equality short-circuit and Store::reset's "is there a stored value?"
        // guard would silently skip such keys, leaving the on-disk state
        // out of sync with Store's view.
        JsonBackend b(m_path);
        auto g = b.group(QStringLiteral("G"));
        QJsonObject payload;
        payload[QStringLiteral("k")] = QStringLiteral("v");
        g->writeJson(QStringLiteral("structured"), payload);
        QVERIFY(g->hasKey(QStringLiteral("structured")));
    }

    void destructor_flushesDirtySynchronousState()
    {
        // QSettings auto-syncs on destruction; PhosphorConfig must do the
        // same so a consumer that wrote under Synchronous mode without
        // calling sync() doesn't silently lose the change at process
        // shutdown.
        {
            JsonBackend b(m_path);
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("n"), 7);
            g.reset();
            // No explicit b.sync() — rely on the destructor to flush.
        }
        QVERIFY(QFile::exists(m_path));
        JsonBackend b2(m_path);
        auto g2 = b2.group(QStringLiteral("G"));
        QCOMPARE(g2->readInt(QStringLiteral("n"), 0), 7);
    }

    /// An edit that is undone in memory leaves the document as the file
    /// holds it. Neither a sync nor the destructor then writes the file, so
    /// its text (here with a layout of its own) stays as it is.
    void undoneEdit_writesNothing()
    {
        const QByteArray text = "{ \"G\": { \"n\": 7 } }\n";
        {
            QFile f(m_path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
        }
        {
            JsonBackend b(m_path);
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("n"), 8);
            g->writeInt(QStringLiteral("n"), 7);
            g.reset();
            QVERIFY(b.isDirty());
            QVERIFY(b.sync());
            QVERIFY(!b.isDirty());
            auto again = b.group(QStringLiteral("G"));
            again->writeInt(QStringLiteral("n"), 9);
            again->writeInt(QStringLiteral("n"), 7);
            again.reset();
            QVERIFY(b.isDirty());
            // The destructor flushes: it writes nothing either.
        }
        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), text);
    }

    /// A backend with a version stamp over a file that has no stamp writes
    /// nothing for an undone edit either. The stamp alone is no change.
    void undoneEdit_overAnUnstampedFile_writesNothing()
    {
        const QByteArray text = "{ \"G\": { \"n\": 7 } }\n";
        {
            QFile f(m_path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
        }
        {
            JsonBackend b(m_path);
            b.setVersionStamp(QStringLiteral("_version"), 3);
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("n"), 8);
            g->writeInt(QStringLiteral("n"), 7);
            g.reset();
            QVERIFY(b.sync());
            QVERIFY(!b.isDirty());
        }
        QFile f(m_path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), text);
    }

    /// The same undone edit over a file that another process changed since
    /// the load writes nothing either. The file holds every change of the
    /// backend already, and the change of the other process stays.
    void undoneEdit_overAChangedFile_keepsTheOtherChange()
    {
        QVERIFY(writeFile(m_path, QByteArray("{ \"G\": { \"n\": 7 } }\n")));
        JsonBackend b(m_path);
        const QByteArray changed("{ \"G\": { \"n\": 7, \"other\": 1 } }\n");
        QVERIFY(writeFile(m_path, changed));
        auto g = b.group(QStringLiteral("G"));
        g->writeInt(QStringLiteral("n"), 8);
        g->writeInt(QStringLiteral("n"), 7);
        g.reset();
        QVERIFY(b.sync());
        QVERIFY(!b.isDirty());
        QCOMPARE(readFile(m_path), changed);
    }

    // ── Commits over a file that another process changed ──────────────────

    /// A commit writes the changes of the backend over the file as it is
    /// then. A key that another process changed, added or removed since the
    /// load keeps that change. A key that both changed takes the value of
    /// the backend.
    void commit_keepsTheChangesOfAnotherProcess()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":1,"both":1,"gone":1},"H":{"x":1,"y":1}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":2,"both":2,"c":3},"H":{"x":1,"y":1},"New":{"z":1}})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 5);
            g->writeInt(QStringLiteral("both"), 9);
        }
        {
            auto h = b.group(QStringLiteral("H"));
            h->deleteKey(QStringLiteral("x"));
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(),
                 object(R"({"G":{"a":5,"b":2,"both":9,"c":3},"H":{"y":1},"New":{"z":1}})"));
        // The in-memory document is what the backend read with its own
        // changes. A reload reads the change of the other process.
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"a":5,"b":1,"both":9,"gone":1},"H":{"y":1}})"));
    }

    /// The backend destroyed with an edit that a Discard undid writes nothing
    /// over the change of another process. Before, it wrote its whole
    /// document, so the old value of the changed key came back.
    void destructor_keepsTheChangeOfAnotherProcess()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"n":7},"Other":{"k":"old"}})")));
        {
            JsonBackend b(m_path);
            {
                auto g = b.group(QStringLiteral("G"));
                g->writeInt(QStringLiteral("n"), 8);
                g->writeInt(QStringLiteral("n"), 7);
            }
            QVERIFY(b.isDirty());
            QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"n":7},"Other":{"k":"a newer value"}})")));
        }
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(),
                 object(R"({"G":{"n":7},"Other":{"k":"a newer value"}})"));
    }

    /// A rewrite of the same size within the same millisecond as the load
    /// is a change too. A check of the size and the modification time alone
    /// misses it.
    void commit_seesARewriteOfTheSameSize()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"n":7},"Other":{"k":"aaa"}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"n":7},"Other":{"k":"bbb"}})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("n"), 8);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"n":8},"Other":{"k":"bbb"}})"));
    }

    /// A second commit after one that kept a change of another process does
    /// not write the old value of that key either. The old value in memory is
    /// no change of the backend.
    void secondCommit_keepsTheChangeOfAnotherProcess()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":1}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":2}})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 3);
        }
        QVERIFY(b.commit());
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 4);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":4,"b":2}})"));
    }

    /// A group that another process removed stays removed, except for the
    /// keys that the backend changed in it.
    void commit_keepsAGroupThatAnotherProcessRemovedRemoved()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":1},"H":{"x":1},"K":{"k":1}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"K":{"k":1}})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 2);
        }
        {
            auto k = b.group(QStringLiteral("K"));
            k->writeInt(QStringLiteral("k"), 2);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":2},"K":{"k":2}})"));
    }

    /// A file that another process emptied after the load, as an
    /// editor that saves in place does before it writes, refuses the flush so
    /// the in-place save is not clobbered. With setOverwriteUnreadable(true),
    /// the flush writes and preserves unchanged keys from lastGoodRoot.
    void commit_overABlankFileRefuses()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":1}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray("\n")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 2);
        }
        QVERIFY(!b.commit());
        QVERIFY(b.loadFailed());
        QVERIFY(b.blankFile());
        QVERIFY(b.isDirty());
        QCOMPARE(readFile(m_path), QByteArray("\n"));

        // Machine-written files opting into setOverwriteUnreadable still flush.
        b.setOverwriteUnreadable(true);
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":2,"b":1}})"));
    }

    /// The last key of a group removed, as a write of a default does, prunes
    /// the group in the document. A key that another process added to the
    /// group stays in the file, also in a nested group.
    void commit_keepsAKeyThatAnotherProcessAddedToAPrunedGroup()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1},"P":{"C":{"x":1}}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":2},"P":{"C":{"x":1,"y":2}}})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->deleteKey(QStringLiteral("a"));
        }
        {
            auto c = b.group(QStringLiteral("P.C"));
            c->deleteKey(QStringLiteral("x"));
        }
        QVERIFY(!b.jsonRootSnapshot().contains(QStringLiteral("G")));
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"b":2},"P":{"C":{"y":2}}})"));
    }

    /// An empty object that this backend adds reaches the file.
    void commit_writesAnAddedEmptyObject()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1}})")));
        JsonBackend b(m_path);
        QJsonObject root = b.jsonRootSnapshot();
        root.insert(QStringLiteral("E"), QJsonObject());
        b.replaceRoot(root);
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":1},"E":{}})"));
    }

    /// A backend with a version stamp over an unstamped file that another
    /// process changed writes its edit and the change of the other process.
    /// The file is version 1, so only a stamp of 1 is true.
    void commit_stampsNoNewerVersionOnAnOldFile_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<QByteArray>("written");
        QTest::newRow("newer") << 3 << QByteArray(R"({"G":{"a":5,"b":2}})");
        QTest::newRow("the first") << 1 << QByteArray(R"({"G":{"a":5,"b":2},"_version":1})");
    }
    void commit_stampsNoNewerVersionOnAnOldFile()
    {
        QFETCH(const int, version);
        QFETCH(const QByteArray, written);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":1}})")));
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), version);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":2}})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 5);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), QJsonDocument::fromJson(written).object());
    }

    /// A file that another process migrated to another schema version since
    /// the load is refused. The keys of this backend have the shape of the
    /// old version. The backend stays dirty.
    void commit_refusesAFileOfAnotherSchemaVersion()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1},"_version":3})")));
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        const QByteArray migrated(R"({"H":{"a":1},"_version":4})");
        QVERIFY(writeFile(m_path, migrated));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 5);
        }
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("changed its schema version")));
        QVERIFY(!b.commit());
        QVERIFY(b.isDirty());
        QCOMPARE(readFile(m_path), migrated);
    }

    /// A backend that loaded an unstamped file refuses a file that another
    /// process then migrated, because its own keys have the old shape.
    void commit_refusesAMigratedFileOverAnUnstampedLoad_data()
    {
        QTest::addColumn<QByteArray>("migrated");
        QTest::newRow("a newer version") << QByteArray(R"({"H":{"a":1},"_version":4})");
        QTest::newRow("the version of this backend") << QByteArray(R"({"H":{"a":1},"_version":3})");
    }
    void commit_refusesAMigratedFileOverAnUnstampedLoad()
    {
        QFETCH(const QByteArray, migrated);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1}})")));
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        QVERIFY(writeFile(m_path, migrated));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 5);
        }
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("changed its schema version")));
        QVERIFY(!b.commit());
        QCOMPARE(readFile(m_path), migrated);
    }

    /// A migration that applies no step leaves the document as it is, also
    /// when another process changed the file since the load.
    void migration_withNoStepChangesNothing()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1},"_version":2})")));
        JsonBackend b(m_path);
        const QByteArray changed(R"({"G":{"a":2},"_version":2})");
        QVERIFY(writeFile(m_path, changed));
        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root[QStringLiteral("_version")] = 2;
             }},
        };
        QVERIFY(b.applyMigration(schema));
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"a":1},"_version":2})"));
        QCOMPARE(readFile(m_path), changed);
    }

    /// With setOverwriteUnreadable, a file broken after a clean load is
    /// replaced by the document whole.
    void overwriteUnreadable_replacesAFileBrokenAfterTheLoad()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1}})")));
        JsonBackend b(m_path);
        b.setOverwriteUnreadable(true);
        QVERIFY(writeFile(m_path, QByteArray("{broken")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("b"), 2);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":1,"b":2}})"));
    }

    /// A migration starts from the file as it is when it runs, so it keeps a
    /// change that another process made after the load, and a later commit
    /// measures its changes from the migrated document.
    void migration_keepsAChangeOfAnotherProcess()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":2}})")));
        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root[QStringLiteral("_version")] = 2;
             }},
        };
        QVERIFY(b.applyMigration(schema));
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":1,"b":2},"_version":2})"));
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1,"b":3},"_version":2})")));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 7);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":7,"b":3},"_version":2})"));
    }

    // ── Deferred sync policy ──────────────────────────────────────────────

    void deferredSync_coalescesRepeatedSyncsIntoOneFlush()
    {
        JsonBackend b(m_path);
        b.setSyncPolicy(JsonBackend::SyncPolicy::Deferred, 50);

        auto g = b.group(QStringLiteral("Group"));
        g->writeInt(QStringLiteral("counter"), 1);
        g.reset();

        // sync() with Deferred policy must NOT have committed anything yet.
        // The file shouldn't exist until the debounce window elapses, even
        // if we sync repeatedly in rapid succession.
        QVERIFY(b.sync());
        QVERIFY(b.sync());
        QVERIFY(b.sync());
        QVERIFY(!QFile::exists(m_path));

        // Wait past the debounce window. QTRY_* pumps the event loop so the
        // QTimer can fire; a bare sleep would keep the timer starved.
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(m_path), 2000);

        // File landed exactly once — the three sync() calls coalesced.
        QJsonDocument doc = QJsonDocument::fromJson(readFile(m_path));
        QCOMPARE(doc.object().value(QStringLiteral("Group")).toObject().value(QStringLiteral("counter")).toInt(), 1);
    }

    void deferredSync_flushPendingCommitsImmediately()
    {
        JsonBackend b(m_path);
        b.setSyncPolicy(JsonBackend::SyncPolicy::Deferred, 10'000); // long window

        auto g = b.group(QStringLiteral("Group"));
        g->writeString(QStringLiteral("k"), QStringLiteral("v"));
        g.reset();

        QVERIFY(b.sync());
        QVERIFY(!QFile::exists(m_path)); // pending

        // flushPending() forces the commit now instead of waiting 10s.
        QVERIFY(b.flushPending());
        QVERIFY(QFile::exists(m_path));

        // Second flushPending() on a now-clean backend is a cheap no-op.
        QVERIFY(b.flushPending());
    }

    void deferredSync_switchBackToSynchronousFlushesPending()
    {
        JsonBackend b(m_path);
        b.setSyncPolicy(JsonBackend::SyncPolicy::Deferred, 10'000);

        auto g = b.group(QStringLiteral("Group"));
        g->writeBool(QStringLiteral("flag"), true);
        g.reset();

        QVERIFY(b.sync()); // deferred; nothing on disk yet
        QVERIFY(!QFile::exists(m_path));

        // Switching back to Synchronous must flush the in-flight deferred
        // write — otherwise a consumer that flips policies mid-write would
        // silently drop the change.
        b.setSyncPolicy(JsonBackend::SyncPolicy::Synchronous);
        QVERIFY(QFile::exists(m_path));
        QCOMPARE(b.syncPolicy(), JsonBackend::SyncPolicy::Synchronous);
    }

    void deferredSync_destructorFlushesPending()
    {
        {
            JsonBackend b(m_path);
            b.setSyncPolicy(JsonBackend::SyncPolicy::Deferred, 10'000);

            auto g = b.group(QStringLiteral("Group"));
            g->writeInt(QStringLiteral("n"), 42);
            g.reset();

            QVERIFY(b.sync()); // deferred
            QVERIFY(!QFile::exists(m_path));
            // scope-exit: ~JsonBackend must flush pending so we don't lose
            // the write when a daemon gets torn down between sync() and the
            // timer firing.
        }
        QVERIFY(QFile::exists(m_path));
        QJsonDocument doc = QJsonDocument::fromJson(readFile(m_path));
        QCOMPARE(doc.object().value(QStringLiteral("Group")).toObject().value(QStringLiteral("n")).toInt(), 42);
    }

    // ─── Unreadable store: writes refused, last good document kept ─────────

    void unreadableStore_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("parse error") << QByteArray("{not json");
        QTest::newRow("non-object root") << QByteArray("[1, 2, 3]");
    }

    /// An unreadable file must never be overwritten by the stand-in root:
    /// that is how a hand edit with one typo used to cost the whole config.
    void unreadableStore()
    {
        QFETCH(QByteArray, bytes);
        QVERIFY(writeFile(m_path, bytes));
        JsonBackend b(m_path);
        QVERIFY(b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k"), QStringLiteral("d")), QStringLiteral("d"));
            g->writeString(QStringLiteral("k"), QStringLiteral("v"));
        }
        QVERIFY(!b.sync());
        QVERIFY(!b.commit());
        QVERIFY(b.isDirty());
        QCOMPARE(readFile(m_path), bytes);
    }

    void missingStore_isNotALoadFailure()
    {
        JsonBackend b(m_path);
        QVERIFY(!b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("v"));
        }
        QVERIFY(b.commit());
        QVERIFY(QFile::exists(m_path));
    }

    /// A reparse that cannot read the file falls back to what this backend
    /// last wrote, not to an empty root, so readers see "unchanged" rather
    /// than every key at its default.
    void failedReparse_keepsLastWrittenDocument()
    {
        JsonBackend b(m_path);
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("written"));
        }
        QVERIFY(b.commit());
        QVERIFY(writeFile(m_path, QByteArray("garbage")));
        b.reparseConfiguration();
        QVERIFY(b.loadFailed());
        QVERIFY(!b.isDirty());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k")), QStringLiteral("written"));
        }

        // Repairing the file and reparsing clears the refusal.
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"repaired"}})")));
        b.reparseConfiguration();
        QVERIFY(!b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k")), QStringLiteral("repaired"));
            g->writeString(QStringLiteral("k"), QStringLiteral("again"));
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path))
                     .object()
                     .value(QStringLiteral("G"))
                     .toObject()
                     .value(QStringLiteral("k"))
                     .toString(),
                 QStringLiteral("again"));
    }

    /// Load::Deferred reads nothing until the first reload, so a caller that
    /// reloads at once reads and reports the file one time. Until then the
    /// root is not the file, so a write must not replace it.
    void deferredLoad_readsAtTheFirstReloadAndRefusesWritesBefore()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"file"}})")));
        JsonBackend b(m_path, JsonBackend::Load::Deferred);
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k"), QStringLiteral("none")), QStringLiteral("none"));
            g->writeString(QStringLiteral("k"), QStringLiteral("early"));
        }
        QVERIFY(!b.commit());
        QVERIFY(readFile(m_path).contains("file"));
        QCOMPARE(b.reload(), QString());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k")), QStringLiteral("file"));
            g->writeString(QStringLiteral("k"), QStringLiteral("late"));
        }
        QVERIFY(b.commit());
        QVERIFY(readFile(m_path).contains("late"));
    }

    void deferredLoad_refusesWritesEvenWhenOverwritingUnreadable()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"file"}})")));
        JsonBackend b(m_path, JsonBackend::Load::Deferred);
        b.setOverwriteUnreadable(true);
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("early"));
        }
        QVERIFY(!b.commit());
        QVERIFY(readFile(m_path).contains("file"));
    }

    /// blankFile() tells a file of only white space from one that holds {}.
    void blankFile_tellsWhiteSpaceFromAnEmptyObject()
    {
        QVERIFY(writeFile(m_path, QByteArray(" \n")));
        JsonBackend b(m_path);
        QVERIFY(b.blankFile());
        QVERIFY(writeFile(m_path, QByteArray("{}")));
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.blankFile());
        QVERIFY(QFile::remove(m_path));
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.blankFile());
    }

    /// reload() is the reparse for a caller that reports problems itself: it
    /// returns the reason, and a clean read ends the refusal that the first
    /// load set. An app reloads this way, and without the second half every
    /// later write stayed refused once it had started on a broken file.
    void reload_reportsAndEndsTheRefusal()
    {
        QVERIFY(writeFile(m_path, QByteArray("{not json")));
        JsonBackend b(m_path);
        QVERIFY(b.loadFailed());
        const QString problem = b.reload();
        QVERIFY(problem.contains(QStringLiteral("does not parse")));
        QVERIFY(b.loadFailed());

        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"fixed"}})")));
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k")), QStringLiteral("fixed"));
            g->writeString(QStringLiteral("k"), QStringLiteral("saved"));
        }
        QVERIFY(b.commit());
        QVERIFY(readFile(m_path).contains("saved"));
    }

    /// A file rewritten since an earlier load but read cleanly by reload() is
    /// not mistaken for one broken after this read.
    void reload_takesTheFileOfItsRead()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"one"}})")));
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"a longer value"}})")));
        QCOMPARE(b.reload(), QString());
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("two"));
        }
        QVERIFY(b.commit());
        QVERIFY(!b.loadFailed());
    }

    void reload_opensAMissingFileAsEmpty()
    {
        JsonBackend b(m_path);
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.loadFailed());
    }

    void blankFileAtStart_refusesWrites_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("white space") << QByteArray(" \n\t\n");
    }

    /// Another process can still run with the settings that the file held. A
    /// write of a process that started on the empty file would replace them
    /// with its own few keys, and the other process would then lose the rest.
    void blankFileAtStart_refusesWrites()
    {
        QFETCH(QByteArray, bytes);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"saved","n":42}})")));
        JsonBackend running(m_path);
        QVERIFY(writeFile(m_path, bytes));

        JsonBackend started(m_path);
        QVERIFY(started.blankFile());
        QVERIFY(started.loadFailed());
        QCOMPARE(started.jsonRootSnapshot(), QJsonObject());
        started.group(QStringLiteral("G"))->writeString(QStringLiteral("k"), QStringLiteral("other"));
        QVERIFY(!started.commit());
        QCOMPARE(readFile(m_path), bytes);
        running.reparseConfiguration();
        QCOMPARE(running.jsonRootSnapshot(), object(R"({"G":{"k":"saved","n":42}})"));

        // A deleted file is a new start, and accepts writes.
        QVERIFY(QFile::remove(m_path));
        QCOMPARE(started.reload(), QString());
        QVERIFY(!started.loadFailed());
        started.group(QStringLiteral("G"))->writeString(QStringLiteral("k"), QStringLiteral("new"));
        QVERIFY(started.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"k":"new"}})"));
    }

    /// A file that becomes empty after a start with no file refuses writes too.
    void blankFileAfterAMissingOne_refusesWrites()
    {
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray("\n")));
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("a"), 1);
        QVERIFY(!b.commit());
        QVERIFY(b.loadFailed());
        QVERIFY(b.blankFile());
        QCOMPARE(readFile(m_path), QByteArray("\n"));
    }

    /// A migration of a backend that found no file does not write into a file
    /// that became empty since then.
    void applyMigration_refusesABlankFileAfterAMissingOne()
    {
        JsonBackend b(m_path);
        QVERIFY(writeFile(m_path, QByteArray("\n")));
        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root[QStringLiteral("_version")] = 2;
             }},
        };
        QVERIFY(!b.applyMigration(schema));
        QVERIFY(b.blankFile());
        QCOMPARE(readFile(m_path), QByteArray("\n"));
    }

    /// An overwriting backend that started on a file with nothing to read
    /// keeps what another process wrote there since then.
    void overwriteUnreadable_mergesAFileThatReadsAgain()
    {
        for (const QByteArray& start : {QByteArray(), QByteArrayLiteral("{broken")}) {
            QVERIFY(writeFile(m_path, start));
            JsonBackend b(m_path);
            b.setOverwriteUnreadable(true);
            QVERIFY(b.loadFailed());
            QVERIFY(writeFile(m_path, QByteArray(R"({"H":{"k":1}})")));
            b.group(QStringLiteral("G"))->writeInt(QStringLiteral("a"), 2);
            QVERIFY(b.commit());
            QVERIFY(!b.loadFailed());
            QVERIFY(!b.blankFile());
            QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"a":2},"H":{"k":1}})"));
        }
    }

    void applyMigration_takesAFileThatReadsAgain()
    {
        Schema schema;
        schema.version = 2;
        schema.versionKey = QStringLiteral("_version");
        schema.migrations = {{1, [](QJsonObject& root) {
                                  root.insert(QStringLiteral("migrated"), true);
                                  root.insert(QStringLiteral("_version"), 2);
                              }}};
        for (const QByteArray& start : {QByteArray(), QByteArrayLiteral("{broken")}) {
            QVERIFY(writeFile(m_path, start));
            JsonBackend b(m_path);
            b.setOverwriteUnreadable(true);
            QVERIFY(b.loadFailed());
            QVERIFY(writeFile(m_path, QByteArray(R"({"_version":1,"H":{"k":1}})")));
            QVERIFY(b.applyMigration(schema));
            QVERIFY(!b.loadFailed());
            QVERIFY(!b.blankFile());
            QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(),
                     object(R"({"_version":2,"migrated":true,"H":{"k":1}})"));
        }
    }

    /// A program that owns its file alone takes an empty one as a new start.
    void whiteSpaceFile_ofAnOverwritingBackend()
    {
        QVERIFY(writeFile(m_path, QByteArray(" \n\t\n")));
        JsonBackend b(m_path);
        b.setOverwriteUnreadable(true);
        QVERIFY(b.blankFile());
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("v"));
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path))
                     .object()
                     .value(QStringLiteral("G"))
                     .toObject()
                     .value(QStringLiteral("k"))
                     .toString(),
                 QStringLiteral("v"));
    }

    /// A refused write stays refused until a reparse reads the repaired
    /// file. Repairing the file alone is not enough: the backend cannot know
    /// it is readable again until it looks.
    void refusedWrite_staysRefusedUntilReparse()
    {
        QVERIFY(writeFile(m_path, QByteArray("garbage")));
        JsonBackend b(m_path);
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("pending"));
        }
        QVERIFY(!b.commit());
        QVERIFY(writeFile(m_path, QByteArray("{}")));
        QVERIFY(!b.commit());
        QCOMPARE(readFile(m_path), QByteArray("{}"));
    }

    /// A file broken AFTER the backend loaded it cleanly is not overwritten
    /// by the next flush. Most writers never reparse before they save, so
    /// the refusal cannot wait for a reparse to notice the breakage.
    void brokenAfterLoad_refusedAtFlush()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"v"}})")));
        JsonBackend b(m_path);
        QVERIFY(!b.loadFailed());
        const QByteArray broken("{ \"G\": { \"k\": oops a hand edit with a typo");
        QVERIFY(writeFile(m_path, broken));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("app"));
        }
        QVERIFY(!b.commit());
        QVERIFY(b.loadFailed());
        QCOMPARE(readFile(m_path), broken);
    }

    /// The opt-out for machine-written files: a failed load does not block
    /// the next write.
    void overwriteUnreadable_writesAnyway()
    {
        QVERIFY(writeFile(m_path, QByteArray("garbage")));
        JsonBackend b(m_path);
        b.setOverwriteUnreadable(true);
        QVERIFY(b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeString(QStringLiteral("k"), QStringLiteral("v"));
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path))
                     .object()
                     .value(QStringLiteral("G"))
                     .toObject()
                     .value(QStringLiteral("k"))
                     .toString(),
                 QStringLiteral("v"));
    }

    void unreadableStore_refusesMigration()
    {
        const QByteArray bytes("{broken");
        QVERIFY(writeFile(m_path, bytes));
        JsonBackend b(m_path);
        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root[QStringLiteral("_version")] = 2;
             }},
        };
        QVERIFY(!b.applyMigration(schema));
        QCOMPARE(readFile(m_path), bytes);
    }

    // ─── Overlay ──────────────────────────────────────────────────────────

    /// Overlay values win over the file's for every typed reader, and file
    /// keys the overlay does not name stay visible.
    void overlay_winsOverFile()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"enabled": true, "volume": 50}})")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({"Audio": {"enabled": false, "device": "hdmi", "gain": 1.5}})"));
        QCOMPARE(b.overlay(), object(R"({"Audio": {"enabled": false, "device": "hdmi", "gain": 1.5}})"));

        auto g = b.group(QStringLiteral("Audio"));
        QCOMPARE(g->readBool(QStringLiteral("enabled"), true), false);
        QCOMPARE(g->readString(QStringLiteral("enabled")), QStringLiteral("false"));
        QCOMPARE(g->readJson(QStringLiteral("enabled")), QJsonValue(false));
        QCOMPARE(g->readString(QStringLiteral("device")), QStringLiteral("hdmi"));
        QCOMPARE(g->readDouble(QStringLiteral("gain")), 1.5);
        QCOMPARE(g->readInt(QStringLiteral("volume")), 50);
    }

    /// hasKey and keyList include keys only the overlay supplies. A
    /// persisted view sees the file alone.
    void overlay_keyListAndHasKeyIncludeOverlayKeys()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"volume": 50}})")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({"Audio": {"device": "hdmi"}})"));
        {
            auto g = b.group(QStringLiteral("Audio"));
            QVERIFY(g->hasKey(QStringLiteral("device")));
            QVERIFY(g->hasKey(QStringLiteral("volume")));
            QStringList keys = g->keyList();
            keys.sort();
            QCOMPARE(keys, (QStringList{QStringLiteral("device"), QStringLiteral("volume")}));
        }
        auto persisted = b.persistedGroup(QStringLiteral("Audio"));
        QVERIFY(!persisted->hasKey(QStringLiteral("device")));
        QCOMPARE(persisted->keyList(), QStringList{QStringLiteral("volume")});
        QCOMPARE(persisted->readString(QStringLiteral("device"), QStringLiteral("none")), QStringLiteral("none"));
    }

    /// reparseConfiguration reloads the file and keeps the overlay winning
    /// over the reloaded values.
    void overlay_survivesReparse()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"enabled": true, "volume": 50}})")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({"Audio": {"enabled": false}})"));

        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"enabled": true, "volume": 70}})")));
        b.reparseConfiguration();

        auto g = b.group(QStringLiteral("Audio"));
        QCOMPARE(g->readBool(QStringLiteral("enabled"), true), false);
        QCOMPARE(g->readInt(QStringLiteral("volume")), 70);
    }

    /// Writing one key of a group the overlay also covers persists that key
    /// and nothing of the overlay: neither the overridden key's overlay value
    /// nor a key only the overlay supplies. Setting the overlay is not a
    /// change either.
    void overlay_fileWriteDoesNotLeakOverlay()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"enabled": true}})")));
        {
            JsonBackend b(m_path);
            b.setOverlay(object(R"({"Audio": {"enabled": false, "device": "hdmi"}, "Extra": {"k": 1}})"));
            QVERIFY(!b.isDirty());

            auto g = b.group(QStringLiteral("Audio"));
            g->writeInt(QStringLiteral("volume"), 80);
            // The written value reads back; the overlay still wins elsewhere.
            QCOMPARE(g->readInt(QStringLiteral("volume")), 80);
            QCOMPARE(g->readBool(QStringLiteral("enabled"), true), false);
            g.reset();
            b.writeRootString(QStringLiteral("rootKey"), QStringLiteral("v"));
            QVERIFY(b.sync());
            QCOMPARE(b.jsonRootSnapshot(), object(R"({"Audio": {"enabled": true, "volume": 80},
                                                      "General": {"rootKey": "v"}})"));
        }
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(),
                 object(R"({"Audio": {"enabled": true, "volume": 80}, "General": {"rootKey": "v"}})"));
    }

    /// deleteKey removes the file's value only: a key the overlay supplies
    /// stays readable, and the delete still reaches disk.
    void overlay_deleteKeyActsOnFileOnly()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"enabled": true, "volume": 50}})")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({"Audio": {"enabled": false}})"));
        {
            auto g = b.group(QStringLiteral("Audio"));
            g->deleteKey(QStringLiteral("enabled"));
            QVERIFY(g->hasKey(QStringLiteral("enabled")));
            QCOMPARE(g->readBool(QStringLiteral("enabled"), true), false);
        }
        QVERIFY(b.sync());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"Audio": {"volume": 50}})"));
    }

    /// Nested groups merge key by key, at every depth, the way merging the
    /// overlay into the document would: a dot-path group sees file and
    /// overlay siblings together, an object-valued key merges rather than
    /// being replaced, and a group only the overlay supplies is enumerated.
    void overlay_nestedGroupsMergeKeyByKey()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({
            "Snapping": {"Other": 1, "Behavior": {"ZoneSpan": {"Enabled": true, "Modifier": 2}}},
            "Keys": {"bindings": {"copy": "ctrl+c", "paste": "ctrl+v"}}
        })")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({
            "Snapping": {"Behavior": {"ZoneSpan": {"Modifier": 5}, "Fresh": {"on": true}}},
            "Keys": {"bindings": {"copy": "ctrl+shift+c"}},
            "Overlaid": {"Only": {"k": 1}}
        })"));
        {
            auto g = b.group(QStringLiteral("Snapping.Behavior.ZoneSpan"));
            QCOMPARE(g->readBool(QStringLiteral("Enabled")), true);
            QCOMPARE(g->readInt(QStringLiteral("Modifier")), 5);
        }
        {
            auto g = b.group(QStringLiteral("Snapping"));
            QCOMPARE(g->keyList(), QStringList{QStringLiteral("Other")});
        }
        {
            auto g = b.group(QStringLiteral("Keys"));
            QCOMPARE(g->readJson(QStringLiteral("bindings")),
                     QJsonValue(object(R"({"copy": "ctrl+shift+c", "paste": "ctrl+v"})")));
        }
        {
            auto g = b.group(QStringLiteral("Overlaid.Only"));
            QCOMPARE(g->readInt(QStringLiteral("k")), 1);
        }
        QStringList groups = b.groupList();
        groups.sort();
        QCOMPARE(groups,
                 (QStringList{QStringLiteral("Keys"), QStringLiteral("Keys.bindings"), QStringLiteral("Overlaid"),
                              QStringLiteral("Overlaid.Only"), QStringLiteral("Snapping"),
                              QStringLiteral("Snapping.Behavior"), QStringLiteral("Snapping.Behavior.Fresh"),
                              QStringLiteral("Snapping.Behavior.ZoneSpan")}));
    }

    /// A non-object overlay value where the file has a group replaces the
    /// group outright, exactly as merging it into the document would.
    void overlay_scalarAtGroupPositionReplacesGroup()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"Audio": {"volume": 50}})")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({"Audio": 5})"));
        {
            auto g = b.group(QStringLiteral("Audio"));
            QVERIFY(!g->hasKey(QStringLiteral("volume")));
        }
        QVERIFY(!b.groupList().contains(QStringLiteral("Audio")));
        // Clearing the overlay restores the file's view.
        b.setOverlay({});
        auto g = b.group(QStringLiteral("Audio"));
        QCOMPARE(g->readInt(QStringLiteral("volume")), 50);
    }

    /// Root keys and resolver-mapped groups see the overlay too: it has the
    /// document's shape, so a group lives wherever the file would put it.
    void overlay_appliesToRootKeysAndResolverPaths()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(
            m_path, object(R"({"General": {"theme": "file", "kept": "yes"}, "Screens": {"a": {"scale": 1}}})")));
        JsonBackend b(m_path);
        b.setPathResolver(std::make_shared<CapturingResolver>());
        b.setOverlay(object(R"({"General": {"theme": "overlay"}, "Screens": {"a": {"scale": 2}, "b": {"scale": 3}}})"));

        QCOMPARE(b.readRootString(QStringLiteral("theme")), QStringLiteral("overlay"));
        QCOMPARE(b.readRootString(QStringLiteral("kept")), QStringLiteral("yes"));
        {
            auto g = b.group(QStringLiteral("Screen:a"));
            QCOMPARE(g->readInt(QStringLiteral("scale")), 2);
        }
        {
            auto g = b.group(QStringLiteral("Screen:b"));
            QCOMPARE(g->readInt(QStringLiteral("scale")), 3);
        }
        QStringList groups = b.groupList();
        groups.sort();
        QCOMPARE(groups, (QStringList{QStringLiteral("Screen:a"), QStringLiteral("Screen:b")}));
    }

    /// A reparse that finds the file unreadable keeps the overlay laid over
    /// the last good document, the persisted view and the snapshot show that
    /// document alone, and a repaired file clears the failure without
    /// dropping the overlay.
    void overlay_laidOverLastGoodRootOnFailedReparse()
    {
        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"G": {"a": 1, "b": 2}})")));
        JsonBackend b(m_path);
        b.setOverlay(object(R"({"G": {"a": 9, "c": 7}})"));

        QVERIFY(writeFile(m_path, QByteArray("garbage")));
        b.reparseConfiguration();
        QVERIFY(b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readInt(QStringLiteral("a")), 9);
            QCOMPARE(g->readInt(QStringLiteral("b")), 2);
            QCOMPARE(g->readInt(QStringLiteral("c")), 7);
        }
        {
            auto g = b.persistedGroup(QStringLiteral("G"));
            QCOMPARE(g->readInt(QStringLiteral("a")), 1);
            QVERIFY(!g->hasKey(QStringLiteral("c")));
        }
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G": {"a": 1, "b": 2}})"));
        QCOMPARE(readFile(m_path), QByteArray("garbage"));

        QVERIFY(JsonBackend::writeJsonAtomically(m_path, object(R"({"G": {"a": 3}})")));
        b.reparseConfiguration();
        QVERIFY(!b.loadFailed());
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readInt(QStringLiteral("a")), 9);
            QVERIFY(!g->hasKey(QStringLiteral("b")));
        }
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G": {"a": 3}})"));
    }

    // ─── Truncation guard, unknown-key preservation, concurrent writers ───

    /// Truncating a previously non-empty config file to 0 bytes or whitespace
    /// (such as an editor saving in place) keeps lastGoodRoot, flags blankFile
    /// and loadFailed, refuses destructive flushes, and recovers cleanly once
    /// valid JSON returns.
    void reload_blankAfterNonEmpty_keepsLastGoodAndRefusesFlush()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"saved","n":42}})")));
        JsonBackend b(m_path);
        QVERIFY(!b.loadFailed());
        QVERIFY(!b.blankFile());

        // Editor truncates the file to 0 bytes mid-save.
        QVERIFY(writeFile(m_path, QByteArray()));
        b.reparseConfiguration();
        QVERIFY(b.blankFile());
        QVERIFY(b.loadFailed());
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"k":"saved","n":42}})"));
        {
            auto g = b.group(QStringLiteral("G"));
            QCOMPARE(g->readString(QStringLiteral("k")), QStringLiteral("saved"));
            QCOMPARE(g->readInt(QStringLiteral("n")), 42);
            // Attempting to write while the file is truncated must not clobber disk.
            g->writeString(QStringLiteral("k"), QStringLiteral("clobber"));
        }
        QVERIFY(!b.sync());
        QVERIFY(!b.commit());
        QCOMPARE(readFile(m_path), QByteArray());

        // If the editor's next intermediate write is half-written JSON,
        // lastGoodRoot must still be intact (not wiped to {}).
        QVERIFY(writeFile(m_path, QByteArray(R"({"G": )")));
        const QString parseErr = b.reload();
        QVERIFY(parseErr.contains(QStringLiteral("does not parse")));
        QVERIFY(!b.blankFile());
        QVERIFY(b.loadFailed());
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"k":"saved","n":42}})"));

        // Valid rewrite clears blankFile and loadFailed and re-enables writes.
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":"updated","n":99}})")));
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.blankFile());
        QVERIFY(!b.loadFailed());
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"k":"updated","n":99}})"));
        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("n"), 100);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(), object(R"({"G":{"k":"updated","n":100}})"));

        // Deliberate delete still resets to empty and accepts writes.
        QVERIFY(QFile::remove(m_path));
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.blankFile());
        QVERIFY(!b.loadFailed());
        QCOMPARE(b.jsonRootSnapshot(), QJsonObject());
    }

    /// A file that held only the version stamp refuses writes too, once it is
    /// empty: another process can have saved settings into it since then.
    void reload_blankAfterVersionOnly_refusesWrites()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"_version":3})")));
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        QVERIFY(!b.loadFailed());

        QVERIFY(writeFile(m_path, QByteArray("\n")));
        QCOMPARE(b.reload(), QString());
        QVERIFY(b.blankFile());
        QVERIFY(b.loadFailed());
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"_version":3})"));

        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("a"), 7);
        }
        QVERIFY(!b.commit());
        QCOMPARE(readFile(m_path), QByteArray("\n"));
    }

    /// Unknown user keys (top-level scalars, top-level objects, and nested
    /// objects inside known groups) survive JsonBackend 3-way merges whether
    /// present at load or added externally before commit.
    void commit_preservesUnknownUserKeysAtEveryDepth()
    {
        QVERIFY(writeFile(
            m_path,
            QByteArray(
                R"({"G":{"known":1,"nestedUnknown":{"x":10,"y":"keep"}},"UserTop":"hello","Custom":{"a":[1,2]}})")));
        JsonBackend b(m_path);

        // External edit adds more unknown top-level and nested keys before commit.
        QVERIFY(writeFile(
            m_path,
            QByteArray(
                R"({"G":{"known":1,"nestedUnknown":{"x":10,"y":"keep"},"extraNested":{"z":true}},"UserTop":"hello","Custom":{"a":[1,2]},"AddedTop":{"flag":1}})")));

        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("known"), 2);
        }
        QVERIFY(b.commit());
        QCOMPARE(
            QJsonDocument::fromJson(readFile(m_path)).object(),
            object(
                R"({"G":{"known":2,"nestedUnknown":{"x":10,"y":"keep"},"extraNested":{"z":true}},"UserTop":"hello","Custom":{"a":[1,2]},"AddedTop":{"flag":1}})"));
    }

    /// Two independent JsonBackend instances racing from separate threads on
    /// disjoint keys preserve every edit from both writers without corruption.
    void concurrentWriters_disjointKeysPreserveBothEdits()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"Shared":{"base":0}})")));

        constexpr int kIterations = 25;
        std::atomic<bool> failed{false};

        auto runWriter = [&](const QString& groupName, const QString& prefix) {
            for (int i = 0; i < kIterations; ++i) {
                JsonBackend writer(m_path);
                if (writer.loadFailed()) {
                    failed.store(true);
                    return;
                }
                {
                    auto g = writer.group(groupName);
                    g->writeInt(prefix + QString::number(i), i);
                }
                if (!writer.commit()) {
                    failed.store(true);
                    return;
                }
            }
        };

        std::thread writerA(runWriter, QStringLiteral("WriterA"), QStringLiteral("a"));
        std::thread writerB(runWriter, QStringLiteral("WriterB"), QStringLiteral("b"));
        writerA.join();
        writerB.join();

        QVERIFY(!failed.load());
        const QByteArray raw = readFile(m_path);
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
        QCOMPARE(err.error, QJsonParseError::NoError);
        QVERIFY(doc.isObject());

        const QJsonObject root = doc.object();
        QCOMPARE(root.value(QStringLiteral("Shared")).toObject().value(QStringLiteral("base")).toInt(), 0);
        const QJsonObject objA = root.value(QStringLiteral("WriterA")).toObject();
        const QJsonObject objB = root.value(QStringLiteral("WriterB")).toObject();
        for (int i = 0; i < kIterations; ++i) {
            QCOMPARE(objA.value(QStringLiteral("a") + QString::number(i)).toInt(-1), i);
            QCOMPARE(objB.value(QStringLiteral("b") + QString::number(i)).toInt(-1), i);
        }
        QVERIFY(!QFile::exists(m_path + QStringLiteral(".lock")));
    }

    /// A file that was unreadable at startup and is then truncated to 0 bytes
    /// by an editor stays loadFailed() and refuses flushes while reload()
    /// returns an empty problem string and sets blankFile().
    void reload_blankAfterStartupCorrupt_staysLoadFailed()
    {
        QVERIFY(writeFile(m_path, QByteArray("{broken")));
        JsonBackend b(m_path);
        QVERIFY(b.loadFailed());
        QVERIFY(!b.blankFile());

        QVERIFY(writeFile(m_path, QByteArray()));
        QCOMPARE(b.reload(), QString());
        QVERIFY(b.blankFile());
        QVERIFY(b.loadFailed());

        {
            auto g = b.group(QStringLiteral("G"));
            g->writeInt(QStringLiteral("k"), 1);
        }
        QVERIFY(!b.commit());
        QCOMPARE(readFile(m_path), QByteArray());

        // Writing valid JSON and reloading ends the refusal.
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"k":2}})")));
        QCOMPARE(b.reload(), QString());
        QVERIFY(!b.blankFile());
        QVERIFY(!b.loadFailed());
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"k":2}})"));
    }

    /// When another process migrates the file between this backend's load and
    /// applyMigration(), applyMigration() adopts the migrated document and
    /// version stamp so a subsequent commit() succeeds cleanly.
    void applyMigration_concurrentMigrationAdoptsStateForSubsequentCommit()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"Old":{"a":1},"_version":1})")));
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), 2);

        // Another process migrates the file on disk to v2 before b calls applyMigration.
        QVERIFY(writeFile(m_path, QByteArray(R"({"New":{"a":1,"fromPeer":7},"_version":2})")));

        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root.insert(QStringLiteral("New"), root.take(QStringLiteral("Old")));
                 root.insert(QStringLiteral("_version"), 2);
             }},
        };

        QVERIFY(b.applyMigration(schema));
        QFile migrated(m_path);
        QVERIFY(migrated.open(QIODevice::ReadOnly));
        QCOMPARE(b.loadedFileHash(), QCryptographicHash::hash(migrated.readAll(), QCryptographicHash::Sha256).toHex());
        migrated.close();
        QVERIFY(!b.isDirty());
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"New":{"a":1,"fromPeer":7},"_version":2})"));

        // Subsequent commit writes cleanly against v2 without schema mismatch.
        {
            auto g = b.group(QStringLiteral("New"));
            g->writeInt(QStringLiteral("a"), 2);
        }
        QVERIFY(b.commit());
        QCOMPARE(QJsonDocument::fromJson(readFile(m_path)).object(),
                 object(R"({"New":{"a":2,"fromPeer":7},"_version":2})"));
    }

    /// A no-op migration on an already-migrated file in a read-only directory
    /// succeeds without creating a sidecar lock file.
    void applyMigration_noOpInReadOnlyDir_succeedsWithoutLock()
    {
        if (::geteuid() == 0) {
            QSKIP("read-only directory test requires a non-root uid");
        }
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1},"_version":2})")));
        JsonBackend b(m_path);

        QVERIFY(QFile::setPermissions(m_tmp->path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const QString probePath = m_tmp->filePath(QStringLiteral(".write-probe"));
        QFile probe(probePath);
        if (probe.open(QIODevice::WriteOnly)) {
            probe.close();
            QFile::remove(probePath);
            QFile::setPermissions(m_tmp->path(),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            QSKIP("filesystem ignores read-only directory permissions");
        }

        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root.insert(QStringLiteral("_version"), 2);
             }},
        };

        const bool ok = b.applyMigration(schema);
        QVERIFY(QFile::setPermissions(m_tmp->path(),
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        QVERIFY(ok);
        QVERIFY(!QFile::exists(m_path + QStringLiteral(".lock")));
    }

    /// Unknown top-level and nested user keys survive applyMigration() intact,
    /// and applyMigration() refuses to overwrite a blank file.
    void applyMigration_preservesUnknownKeysAndRefusesBlankFile()
    {
        QVERIFY(writeFile(
            m_path,
            QByteArray(
                R"({"G":{"known":1,"nestedUnknown":{"x":9}},"UserTop":"keep","Custom":{"arr":[1,2]},"_version":1})")));
        JsonBackend b(m_path);

        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 QJsonObject g = root.value(QStringLiteral("G")).toObject();
                 g.insert(QStringLiteral("migrated"), true);
                 root.insert(QStringLiteral("G"), g);
                 root.insert(QStringLiteral("_version"), 2);
             }},
        };

        QVERIFY(b.applyMigration(schema));
        QCOMPARE(
            QJsonDocument::fromJson(readFile(m_path)).object(),
            object(
                R"({"G":{"known":1,"migrated":true,"nestedUnknown":{"x":9}},"UserTop":"keep","Custom":{"arr":[1,2]},"_version":2})"));

        // Truncate disk to blank before a v2 -> v3 migration: must refuse.
        QVERIFY(writeFile(m_path, QByteArray()));
        Schema schemaV3;
        schemaV3.version = 3;
        schemaV3.migrations = {
            {2,
             [](QJsonObject& root) {
                 root.insert(QStringLiteral("_version"), 3);
             }},
        };
        QVERIFY(!b.applyMigration(schemaV3));
        QVERIFY(b.loadFailed());
        QVERIFY(b.blankFile());
        QCOMPARE(readFile(m_path), QByteArray());
    }

    /// applyMigration() runs each pending migration step callback exactly once
    /// (inside the advisory lock, never once on the unlocked probe and again
    /// under the lock), and a stalled step that mutates without bumping the
    /// version never overwrites the backend's in-memory root.
    void applyMigration_executesStepExactlyOnceAndDoesNotAdoptStalledStep()
    {
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"v":10},"_version":1})")));
        JsonBackend b(m_path);

        int invocations = 0;
        Schema schema;
        schema.version = 2;
        schema.migrations = {
            {1,
             [&invocations](QJsonObject& root) {
                 ++invocations;
                 QJsonObject g = root.value(QStringLiteral("G")).toObject();
                 g.insert(QStringLiteral("v"), g.value(QStringLiteral("v")).toInt() + 1);
                 root.insert(QStringLiteral("G"), g);
                 root.insert(QStringLiteral("_version"), 2);
             }},
        };

        QVERIFY(b.applyMigration(schema));
        QCOMPARE(invocations, 1);
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"v":11},"_version":2})"));

        // A stalled step that mutates snapshot without bumping _version must
        // not overwrite d->root.
        Schema stalled;
        stalled.version = 3;
        stalled.migrations = {
            {2,
             [](QJsonObject& root) {
                 root.insert(QStringLiteral("corrupted"), true);
             }},
        };
        QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("did not bump '_version' to 3")));
        QVERIFY(b.applyMigration(stalled));
        QVERIFY(!b.jsonRootSnapshot().contains(QStringLiteral("corrupted")));
        QCOMPARE(b.jsonRootSnapshot(), object(R"({"G":{"v":11},"_version":2})"));
    }

    /// The program could not migrate its file. The file stays as it was, and the backend shows nothing of it.
    void requiresCurrentVersion_refusesAnOldFile_data()
    {
        QTest::addColumn<QByteArray>("old");
        QTest::newRow("version 1") << QByteArray(R"({"A": {"k": 1}, "_version": 1})");
        QTest::newRow("no version") << QByteArray(R"({"A": {"k": 1}})");
    }
    void requiresCurrentVersion_refusesAnOldFile()
    {
        QFETCH(const QByteArray, old);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("config.json"));
        const auto write = [&path](const QByteArray& text) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        const auto read = [&path] {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const auto current = QByteArrayLiteral(R"({"A": {"k": 5}, "_version": 2})");
        QVERIFY(write(old));
        {
            JsonBackend b(path);
            b.setVersionStamp(QStringLiteral("_version"), 2);
            b.setRequiresCurrentVersion(true);
            QVERIFY(b.loadFailed() && b.waitsForConversion());
            QCOMPARE(b.group(QStringLiteral("A"))->readInt(QStringLiteral("k")), 0);
            b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 2);
            QVERIFY(!b.commit());
        }
        QCOMPARE(read(), old);

        // Another program migrates it.
        JsonBackend b(path);
        b.setVersionStamp(QStringLiteral("_version"), 2);
        b.setRequiresCurrentVersion(true);
        QVERIFY(write(current));
        b.reparseConfiguration();
        QVERIFY(!b.loadFailed() && !b.waitsForConversion());
        QCOMPARE(b.group(QStringLiteral("A"))->readInt(QStringLiteral("k")), 5);
        // Only the version goes away, so the file is not old.
        QVERIFY(write(R"({"A": {"k": 6}})"));
        b.reparseConfiguration();
        QVERIFY(!b.loadFailed());
        // An old backup comes back between the load and the flush.
        b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 2);
        QVERIFY(write(R"({"A": {"k": 7}, "_version": 1})"));
        QVERIFY(!b.commit());
        QVERIFY(b.loadFailed() && b.waitsForConversion());

        // A broken file is a fault, and no conversion is due.
        QVERIFY(write("{"));
        b.reparseConfiguration();
        QVERIFY(b.loadFailed() && !b.waitsForConversion());
    }

    /// A migration of the schema does not hide the file of an earlier format either, also with an unsaved edit.
    void conversionCheck_refusesTheMigration()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("config.json"));
        const QString old = dir.filePath(QStringLiteral("oldrc"));
        Schema schema;
        schema.version = 2;
        schema.versionKey = QStringLiteral("_version");
        schema.migrations = {{1, [](QJsonObject& root) {
                                  root[QStringLiteral("_version")] = 2;
                              }}};
        JsonBackend b(path);
        b.setConversionCheck([old](const QJsonObject&) {
            return QFile::exists(old);
        });
        b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 2);
        QFile f(old);
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write("[A]") == 3);
        f.close();
        QVERIFY(!b.applyMigration(schema));
        QVERIFY(b.waitsForConversion());
        QVERIFY(!QFile::exists(path));
    }

    /// The program could not convert its file of an earlier format. No write creates a file that hides it.
    /// A user makes a file by hand, with no version. The check knows that no migration failed on it, so a save stamps
    /// it, and the next start does not migrate it as version 1.
    void conversionCheck_speaksForAFileWithoutAVersion_data()
    {
        QTest::addColumn<bool>("isRequired");
        QTest::addColumn<int>("version");
        QTest::newRow("the check alone") << false << 3;
        QTest::newRow("the current version is required") << true << 0;
    }
    void conversionCheck_speaksForAFileWithoutAVersion()
    {
        QFETCH(const bool, isRequired);
        QFETCH(const int, version);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("config.json"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(R"({"A": {"k": 1}})") > 0);
        file.close();
        JsonBackend b(path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        b.setRequiresCurrentVersion(isRequired);
        b.setConversionCheck([](const QJsonObject&) {
            return false;
        });
        b.group(QStringLiteral("A"))->writeInt(QStringLiteral("k"), 2);
        QCOMPARE(b.commit(), !isRequired);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(root.value(QStringLiteral("_version")).toInt(), version);
        QCOMPARE(root.value(QStringLiteral("A")).toObject().value(QStringLiteral("k")).toInt(), isRequired ? 1 : 2);
    }
    void conversionCheck_refusesWritesUntilTheConversion()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("config.json"));
        const QString old = dir.filePath(QStringLiteral("oldrc"));
        const auto write = [](const QString& file, const QByteArray& text) {
            QFile f(file);
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        QVERIFY(write(old, "[A]\nk=1\n"));
        // The conversion makes the file first and takes the "_old" key out last.
        const auto isDue = [old, path](const QJsonObject& document) {
            return document.contains(QStringLiteral("_old")) || (!QFile::exists(path) && QFile::exists(old));
        };
        {
            JsonBackend b(path);
            QVERIFY(!b.loadFailed());
            b.setConversionCheck(isDue);
            QVERIFY(b.loadFailed());
            b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 2);
            QVERIFY(!b.commit());
            b.reparseConfiguration();
            QVERIFY(b.loadFailed());
            b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 2);
        }
        QVERIFY(!QFile::exists(path));

        // Another program converts it.
        JsonBackend b(path);
        b.setConversionCheck(isDue);
        QVERIFY(write(path, R"({"A": {"k": 1}, "_old": 1})"));
        b.reparseConfiguration();
        QVERIFY(b.loadFailed() && b.waitsForConversion());
        QCOMPARE(b.group(QStringLiteral("A"))->readInt(QStringLiteral("k")), 0);
        QVERIFY(write(path, R"({"A": {"k": 1}})"));
        b.reparseConfiguration();
        QVERIFY(!b.loadFailed());
        QCOMPARE(b.group(QStringLiteral("A"))->readInt(QStringLiteral("k")), 1);
        b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 2);
        QVERIFY(b.commit());

        // The old file is gone and nothing took its place, so the backend starts a new file.
        QVERIFY(QFile::remove(path) && QFile::remove(old));
        b.reparseConfiguration();
        QVERIFY(!b.loadFailed());
        b.group(QStringLiteral("B"))->writeInt(QStringLiteral("k"), 3);
        QVERIFY(b.commit());
    }

    /// A migration that did not run runs at the next start, also when this
    /// backend saved a setting in between.
    void commit_afterAFailedMigrationLeavesTheFileOld_data()
    {
        QTest::addColumn<QByteArray>("change"); // Of the file, between the failure and the save.
        QTest::newRow("same file") << QByteArray();
        QTest::newRow("changed file") << QByteArray(R"({"old":1,"other":2})");
        QTest::newRow("broken file") << QByteArray("{broken");
    }
    void commit_afterAFailedMigrationLeavesTheFileOld()
    {
        using namespace std::chrono_literals;
        QFETCH(const QByteArray, change);
        Schema schema;
        schema.version = 2;
        schema.versionKey = QStringLiteral("_version");
        schema.migrations = {
            {1,
             [](QJsonObject& root) {
                 root.insert(QStringLiteral("new"), root.take(QStringLiteral("old")));
                 root.insert(QStringLiteral("_version"), 2);
             }},
        };
        QVERIFY(writeFile(m_path, QByteArray(R"({"old":1})")));
        {
            JsonBackend b(m_path);
            b.setOverwriteUnreadable(true);
            b.setLockTimeout(0ms);
            b.setVersionStamp(schema.versionKey, schema.version);
            QFile lock(m_path + QStringLiteral(".lock"));
            QVERIFY(lock.open(QIODevice::ReadWrite));
            QCOMPARE(::flock(lock.handle(), LOCK_EX | LOCK_NB), 0);
            QVERIFY(!b.applyMigration(schema));
            QVERIFY(b.lockTimedOut());
            lock.close();
            if (!change.isEmpty()) {
                QVERIFY(writeFile(m_path, change));
            }
            // An export of it needs the migration too.
            QJsonObject exported = b.jsonRootSnapshot();
            b.applyVersionStamp(exported);
            QCOMPARE(exported, object(R"({"old":1})"));
            for (const int value : {2, 3}) {
                b.group(QStringLiteral("G"))->writeInt(QStringLiteral("a"), value);
                QVERIFY(b.commit());
                QVERIFY(!object(readFile(m_path).constData()).contains(schema.versionKey));
            }
        }
        JsonBackend next(m_path);
        QVERIFY(next.applyMigration(schema));
        const QJsonObject root = object(readFile(m_path).constData());
        QCOMPARE(root.value(QStringLiteral("new")), QJsonValue(1));
        QCOMPARE(root.value(QStringLiteral("G")), QJsonValue(object(R"({"a":3})")));
        QCOMPARE(root.value(schema.versionKey), QJsonValue(2));
    }

    /// A write that failed leaves no stamp behind for an old file that comes
    /// after it.
    void commit_afterAFailedWriteStampsNoOldFile()
    {
        if (::geteuid() == 0) {
            QSKIP("root can write into a read-only directory");
        }
        QVERIFY(QDir().mkpath(m_path + QStringLiteral(".d")));
        const QString dir = m_path + QStringLiteral(".d");
        const QString path = dir + QStringLiteral("/config.json");
        QVERIFY(writeFile(path + QStringLiteral(".lock"), {}));
        JsonBackend b(path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("a"), 5);
        QVERIFY(QFile::setPermissions(dir, QFile::ReadOwner | QFile::ExeOwner));
        const bool isWritten = b.commit();
        QVERIFY(QFile::setPermissions(dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(!isWritten);
        QVERIFY(writeFile(path, QByteArray(R"({"old":1})")));
        QVERIFY(b.commit());
        QCOMPARE(object(readFile(path).constData()), object(R"({"old":1,"G":{"a":5}})"));
    }

    /// The backend knows the version that the file has after a flush, also
    /// when the flush had nothing to write or another process gave the version.
    void commit_takesTheVersionOfTheFile_data()
    {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("theirs");
        QTest::addColumn<int>("version");
        QTest::newRow("nothing to write") << QByteArray() << QByteArray(R"({"G":{"a":1},"_version":3})") << 3;
        QTest::newRow("an old version") << QByteArray(R"({"old":1})") << QByteArray(R"({"old":1,"_version":1})") << 1;
    }
    void commit_takesTheVersionOfTheFile()
    {
        QFETCH(const QByteArray, before);
        QFETCH(const QByteArray, theirs);
        QFETCH(const int, version);
        if (!before.isEmpty()) {
            QVERIFY(writeFile(m_path, before));
        }
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("a"), 1);
        QVERIFY(writeFile(m_path, theirs));
        QVERIFY(b.commit());
        QCOMPARE(b.jsonRootSnapshot().value(QStringLiteral("_version")).toInt(), version);
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("b"), 2);
        QVERIFY(b.commit());
        const QJsonObject root = object(readFile(m_path).constData());
        QCOMPARE(root.value(QStringLiteral("_version")).toInt(), version);
        QCOMPARE(root.value(QStringLiteral("G")), QJsonValue(object(R"({"a":1,"b":2})")));
    }

    /// The user removes the version by hand while the program runs. The
    /// settings are not old, so the version comes back, also when the program
    /// read the file again before.
    void commit_bringsARemovedVersionBack_data()
    {
        QTest::addColumn<bool>("isReadAgain");
        QTest::newRow("no reload") << false;
        QTest::newRow("reload") << true;
    }
    void commit_bringsARemovedVersionBack()
    {
        QFETCH(const bool, isReadAgain);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1},"_version":3})")));
        JsonBackend b(m_path);
        b.setVersionStamp(QStringLiteral("_version"), 3);
        QVERIFY(writeFile(m_path, QByteArray(R"({"G":{"a":1}})")));
        if (isReadAgain) {
            b.reparseConfiguration();
        }
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("a"), 2);
        QVERIFY(b.commit());
        QCOMPARE(object(readFile(m_path).constData()), object(R"({"G":{"a":2},"_version":3})"));
    }

    /// The hash is the one of the bytes in the file, and a write of the backend
    /// is no load.
    void loadedFileHash_isTheHashOfTheBytes()
    {
        const auto hashOf = [](const QByteArray& bytes) {
            return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        };
        JsonBackend b(m_path);
        QVERIFY(b.loadedFileHash().isEmpty());
        for (const QByteArray& bytes : {QByteArray("{\"G\":{\"v\":1}}"), QByteArray("{\r\n \"G\": {\"v\": 2}\r\n}\r\n"),
                                        QByteArray("{ broken"), QByteArray("\n"), QByteArray("")}) {
            QVERIFY(writeFile(m_path, bytes));
            b.reload();
            QCOMPARE(b.loadedFileHash(), hashOf(bytes));
        }
        const QByteArray good("{\"G\":{\"v\":3}}");
        QVERIFY(writeFile(m_path, good));
        b.reparseConfiguration();
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("v"), 4);
        QVERIFY(b.commit());
        QCOMPARE(b.loadedFileHash(), hashOf(good));
        QCOMPARE(JsonBackend(m_path).loadedFileHash().size(), 64);
        QVERIFY(QFile::remove(m_path));
        b.reparseConfiguration();
        QVERIFY(b.loadedFileHash().isEmpty());
    }

    /// Each carriage return goes before the parser sees it, also in a text.
    void carriageReturn_isNoPartOfAValue()
    {
        QVERIFY(writeFile(m_path, QByteArray("{\"G\":{\"v\":\"a\r\nb\"}}\r\n")));
        JsonBackend b(m_path);
        QCOMPARE(b.group(QStringLiteral("G"))->readString(QStringLiteral("v")), QStringLiteral("a\nb"));
    }

    void commit_waitsOnlyAsLongAsTheCallerAllows()
    {
        using namespace std::chrono_literals;
        const QByteArray before("{\"G\":{\"v\":1}}");
        QVERIFY(writeFile(m_path, before));
        JsonBackend b(m_path);
        QCOMPARE(b.lockTimeout(), 5000ms);
        PhosphorFsLoader::FileLock::setDefaultTimeout(70ms);
        QCOMPARE(b.lockTimeout(), 70ms);
        PhosphorFsLoader::FileLock::setDefaultTimeout(5000ms);
        b.setLockTimeout(-5ms);
        QCOMPARE(b.lockTimeout(), 0ms);
        b.setLockTimeout(50ms);
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("v"), 2);

        QFile lock(m_path + QStringLiteral(".lock"));
        QVERIFY(lock.open(QIODevice::ReadWrite));
        QCOMPARE(::flock(lock.handle(), LOCK_EX | LOCK_NB), 0);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!b.commit());
        const qint64 waited = timer.elapsed();
        QVERIFY2(waited >= 50 && waited < 2000, qPrintable(QString::number(waited)));
        QVERIFY(b.lockTimedOut());
        QVERIFY(b.isDirty());
        QCOMPARE(readFile(m_path), before);

        lock.close();
        QVERIFY(b.commit());
        QVERIFY(!b.lockTimedOut());
        QCOMPARE(JsonBackend(m_path).group(QStringLiteral("G"))->readInt(QStringLiteral("v")), 2);

        // A deferred write tries again after the other holder is gone.
        QVERIFY(lock.open(QIODevice::ReadWrite));
        QCOMPARE(::flock(lock.handle(), LOCK_EX | LOCK_NB), 0);
        b.setLockTimeout(0ms);
        b.setSyncPolicy(JsonBackend::SyncPolicy::Deferred, 10);
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("v"), 3);
        QVERIFY(b.sync());
        QTRY_VERIFY(b.lockTimedOut());
        lock.close();
        QTRY_VERIFY(!b.isDirty());
        QCOMPARE(JsonBackend(m_path).group(QStringLiteral("G"))->readInt(QStringLiteral("v")), 3);
        b.setSyncPolicy(JsonBackend::SyncPolicy::Synchronous);

        // The lock is not the reason of the next failure.
        QVERIFY(lock.open(QIODevice::ReadWrite));
        QCOMPARE(::flock(lock.handle(), LOCK_EX | LOCK_NB), 0);
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("v"), 4);
        QVERIFY(!b.commit());
        QVERIFY(b.lockTimedOut());
        lock.close();
        QVERIFY(writeFile(m_path, "{ not json"));
        QVERIFY(!b.reload().isEmpty());
        b.group(QStringLiteral("G"))->writeInt(QStringLiteral("v"), 5);
        QVERIFY(!b.commit());
        QVERIFY(!b.lockTimedOut());
    }

private:
    [[nodiscard]] static bool writeFile(const QString& path, const QByteArray& bytes)
    {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
    }

    /// Parse a JSON object literal. Test inputs are always well formed.
    static QJsonObject object(const char* json)
    {
        return QJsonDocument::fromJson(QByteArray(json)).object();
    }

    static QByteArray readFile(const QString& path)
    {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            return {};
        }
        return f.readAll();
    }
    std::unique_ptr<QTemporaryDir> m_tmp;
    QString m_path;
};

} // namespace PhosphorConfig::tests

QTEST_MAIN(PhosphorConfig::tests::TestJsonBackend)
#include "test_json_backend.moc"
