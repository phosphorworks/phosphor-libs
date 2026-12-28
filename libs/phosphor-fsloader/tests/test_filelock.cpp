// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/FileLock.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <chrono>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace PhosphorFsLoader;

class TestFileLock : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testAcquireAndRelease_cleansUpLockFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString target = dir.filePath(QStringLiteral("config.json"));
        const QString expectedLock = target + QStringLiteral(".lock");

        {
            FileLock lock = FileLock::acquire(target);
            QVERIFY(lock.isLocked());
            QCOMPARE(lock.lockFilePath(), expectedLock);
            QVERIFY(QFile::exists(expectedLock));
        }

        QVERIFY(!QFile::exists(expectedLock));
    }

    void testPermissions_mode0600()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString target = dir.filePath(QStringLiteral("secret.json"));

        FileLock lock = FileLock::acquire(target);
        QVERIFY(lock.isLocked());

        struct stat st{};
        const QByteArray encoded = QFile::encodeName(lock.lockFilePath());
        QCOMPARE(::lstat(encoded.constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, mode_t{0600});
    }

    void testContendedLock_timesOutThenSucceedsAfterRelease()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString target = dir.filePath(QStringLiteral("state.json"));

        FileLock first = FileLock::acquire(target);
        QVERIFY(first.isLocked());

        // Zero-timeout attempt fails immediately while first holds the lock.
        FileLock second(target);
        QVERIFY(!second.tryLock(0));
        QVERIFY(!second.isLocked());

        // Bounded timeout also fails while first keeps holding the lock.
        const auto start = std::chrono::steady_clock::now();
        QVERIFY(!second.tryLock(40));
        const auto elapsedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        QVERIFY2(elapsedMs >= 30, "Bounded timeout returned too early");

        // Releasing the first lock lets the second acquire immediately.
        first.unlock();
        QVERIFY(!first.isLocked());
        QVERIFY(second.tryLock(500));
        QVERIFY(second.isLocked());
    }

    void testMoveSemantics_transfersOwnership()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString targetA = dir.filePath(QStringLiteral("moved-a.json"));
        const QString targetB = dir.filePath(QStringLiteral("moved-b.json"));

        FileLock first = FileLock::acquire(targetA);
        QVERIFY(first.isLocked());

        FileLock moved(std::move(first));
        QVERIFY(!first.isLocked());
        QVERIFY(moved.isLocked());

        // Lock is still held by moved, so a rival handle cannot acquire it.
        FileLock rivalA(targetA);
        QVERIFY(!rivalA.tryLock(0));

        // Move-assign onto another already-locked handle: the displaced lock
        // file must be released and unlinked immediately while targetA stays locked.
        FileLock holderB = FileLock::acquire(targetB);
        QVERIFY(holderB.isLocked());
        QVERIFY(QFile::exists(targetB + QStringLiteral(".lock")));

        holderB = std::move(moved);
        QVERIFY(!moved.isLocked());
        QVERIFY(holderB.isLocked());
        QCOMPARE(holderB.lockFilePath(), targetA + QStringLiteral(".lock"));
        QVERIFY(!QFile::exists(targetB + QStringLiteral(".lock")));

        FileLock rivalB(targetB);
        QVERIFY(rivalB.tryLock(0));
        rivalB.unlock();
        QVERIFY(!rivalA.tryLock(0));

        // Self-move assignment must leave the held lock intact.
        FileLock& selfAlias = holderB;
        holderB = std::move(selfAlias);
        QVERIFY(holderB.isLocked());
        QVERIFY(!rivalA.tryLock(0));

        holderB.unlock();
        QVERIFY(rivalA.tryLock(0));
    }

    /// A lock without a time of its own waits as long as the program says.
    void testDefaultTimeout_countsWithoutATime()
    {
        using namespace std::chrono_literals;
        QCOMPARE(FileLock::defaultTimeout(), 5000ms);
        const auto restore = qScopeGuard([] {
            FileLock::setDefaultTimeout(std::chrono::milliseconds(FileLock::DefaultTimeoutMs));
        });
        FileLock::setDefaultTimeout(-1ms);
        QCOMPARE(FileLock::defaultTimeout(), 0ms);
        FileLock::setDefaultTimeout(50ms);

        QTemporaryDir dir;
        const QString target = dir.filePath(QStringLiteral("data.json"));
        const FileLock holder = FileLock::acquire(target);
        QVERIFY(holder.isLocked());
        QElapsedTimer timer;
        timer.start();
        const FileLock second = FileLock::acquire(target);
        QVERIFY(!second.isLocked() && second.timedOut());
        FileLock third(target);
        QVERIFY(!third.tryLock() && third.timedOut());
        const qint64 waited = timer.elapsed();
        QVERIFY2(waited >= 100 && waited < 2000, qPrintable(QString::number(waited)));

        // Only for this thread, and only while the object lives.
        {
            const FileLock::ScopedTimeout longer(70ms);
            {
                const FileLock::ScopedTimeout none(-1ms);
                QCOMPARE(FileLock::defaultTimeout(), 0ms);
            }
            QCOMPARE(FileLock::defaultTimeout(), 70ms);
            std::chrono::milliseconds other{};
            std::thread([&other] {
                other = FileLock::defaultTimeout();
            }).join();
            QCOMPARE(other, 50ms);
        }
        QCOMPARE(FileLock::defaultTimeout(), 50ms);
    }

    void testEmptyPath_failsClosed()
    {
        FileLock lock(QString{});
        QVERIFY(!lock.tryLock(10));
        QVERIFY(!lock.isLocked());
        QVERIFY(lock.lockFilePath().isEmpty());
    }

    void testSymlinkLockPath_refused()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString decoy = dir.filePath(QStringLiteral("decoy.txt"));
        {
            QFile f(decoy);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("untouched");
        }
        const QString target = dir.filePath(QStringLiteral("config.json"));
        const QString lockPath = target + QStringLiteral(".lock");
        QCOMPARE(::symlink(QFile::encodeName(decoy).constData(), QFile::encodeName(lockPath).constData()), 0);

        FileLock lock(target);
        QVERIFY(!lock.tryLock(10));
        QVERIFY(!lock.isLocked());
    }

    void testConcurrentThreads_mutualExclusion()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString target = dir.filePath(QStringLiteral("shared.json"));

        constexpr int kThreads = 4;
        constexpr int kIterations = 25;
        std::atomic<int> activeHolders{0};
        std::atomic<bool> overlapDetected{false};
        std::atomic<int> completed{0};
        int sharedCounter = 0;

        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&] {
                for (int i = 0; i < kIterations; ++i) {
                    FileLock lock = FileLock::acquire(target, 5000);
                    if (!lock.isLocked()) {
                        overlapDetected.store(true);
                        return;
                    }
                    const int concurrent = activeHolders.fetch_add(1) + 1;
                    if (concurrent > 1) {
                        overlapDetected.store(true);
                    }
                    const int before = sharedCounter;
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                    sharedCounter = before + 1;
                    activeHolders.fetch_sub(1);
                    completed.fetch_add(1);
                }
            });
        }
        for (auto& w : workers) {
            w.join();
        }

        QVERIFY(!overlapDetected.load());
        QCOMPARE(completed.load(), kThreads * kIterations);
        QCOMPARE(sharedCounter, kThreads * kIterations);
        QVERIFY(!QFile::exists(target + QStringLiteral(".lock")));
    }

    void testOnlyAnotherHolderCountsAsTimedOut()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString target = tmp.filePath(QStringLiteral("settings.json"));
        FileLock holder(target);
        QVERIFY(holder.tryLock(0));
        QVERIFY(!holder.timedOut());
        FileLock second(target);
        QVERIFY(!second.tryLock(10));
        QVERIFY(second.timedOut());
        holder.unlock();
        QVERIFY(second.tryLock(0));
        QVERIFY(!second.timedOut());

        // The lock file cannot open, because its path is a directory.
        QVERIFY(QDir(tmp.path()).mkdir(QStringLiteral("other.json.lock")));
        FileLock broken(tmp.filePath(QStringLiteral("other.json")));
        QVERIFY(!broken.tryLock(10));
        QVERIFY(!broken.timedOut());
    }
};

QTEST_GUILESS_MAIN(TestFileLock)
#include "test_filelock.moc"
