// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The thread that reads the pipes of a ClipboardDevice, without a clipboard.

#include "clipboardpipereader.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSet>
#include <QTest>

#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <expected>
#include <optional>
#include <thread>

using PhosphorWayland::ClipboardPipeReader;
using End = ClipboardPipeReader::End;

namespace {

constexpr qint64 Limit = 1000;

using Ends = ClipboardPipeReader::Ends;

Ends makePipe()
{
    return ClipboardPipeReader::makePipe().value_or(Ends{});
}

bool hasResult(const ClipboardPipeReader& reader, int milliseconds = 20000)
{
    pollfd ready{.fd = reader.resultFd(), .events = POLLIN, .revents = 0};
    return ::poll(&ready, 1, milliseconds) == 1;
}

/// True when nobody can read what goes into @p writeEnd.
bool isUnread(int writeEnd, int milliseconds = 20000)
{
    pollfd end{.fd = writeEnd, .events = 0, .revents = 0};
    return ::poll(&end, 1, milliseconds) == 1 && (end.revents & POLLERR);
}

int openFiles()
{
    return static_cast<int>(
        QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot).size());
}

} // namespace

class TestClipboardPipeReader : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    /// Only the read end does not block, and no program that this one starts gets an end.
    void thePipeForARequest()
    {
        const Ends pipe = makePipe();
        QVERIFY(pipe.read >= 0 && pipe.write >= 0);
        QVERIFY(::fcntl(pipe.read, F_GETFL) & O_NONBLOCK);
        QVERIFY(!(::fcntl(pipe.write, F_GETFL) & O_NONBLOCK));
        QVERIFY(::fcntl(pipe.read, F_GETFD) & FD_CLOEXEC);
        QVERIFY(::fcntl(pipe.write, F_GETFD) & FD_CLOEXEC);
        ::close(pipe.read);
        ::close(pipe.write);
    }

    /// The request to the other program needs a third file, so two free places are not enough.
    void aPipeNeedsAPlaceForTheRequest()
    {
        const int files = openFiles();
        const Ends probe = makePipe();
        const int third = ::fcntl(probe.read, F_DUPFD_CLOEXEC, 0);
        QVERIFY(third > std::max(probe.read, probe.write));
        ::close(third);
        ::close(probe.read);
        ::close(probe.write);
        rlimit before{};
        QCOMPARE(::getrlimit(RLIMIT_NOFILE, &before), 0);
        const auto makeWith = [&before](int limit) {
            rlimit few = before;
            few.rlim_cur = rlim_t(limit);
            ::setrlimit(RLIMIT_NOFILE, &few);
            const std::expected<Ends, int> made = ClipboardPipeReader::makePipe();
            ::setrlimit(RLIMIT_NOFILE, &before);
            return made;
        };
        const std::expected<Ends, int> refused = makeWith(third);
        QVERIFY(!refused);
        QCOMPARE(refused.error(), EMFILE);
        QCOMPARE(openFiles(), files);
        const std::expected<Ends, int> made = makeWith(third + 1);
        QVERIFY(made);
        ::close(made->read);
        ::close(made->write);
    }

    void theEndOfARead_data()
    {
        QTest::addColumn<int>("size");
        QTest::addColumn<bool>("isComplete");
        QTest::newRow("nothing") << 0 << true;
        QTest::newRow("some") << 5 << true;
        QTest::newRow("the limit") << int(Limit) << true;
        QTest::newRow("more than the limit") << int(Limit) + 1 << false;
    }

    void theEndOfARead()
    {
        QFETCH(const int, size);
        QFETCH(const bool, isComplete);
        const auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        QVERIFY(!hasResult(*reader, 0));
        QVERIFY(!reader->takeResult());
        const Ends pipe = makePipe();
        const QByteArray content(size, 'a');
        QCOMPARE(::write(pipe.write, content.constData(), static_cast<std::size_t>(size)), ssize_t(size));
        ::close(pipe.write);
        reader->add(7, pipe.read, Limit);
        QVERIFY(hasResult(*reader));
        const auto result = reader->takeResult();
        QVERIFY(result);
        QCOMPARE(result->id, quint64(7));
        QVERIFY(result->end == (isComplete ? End::Complete : End::TooLarge));
        QCOMPARE(result->data, isComplete ? content : QByteArray());
        QVERIFY(!hasResult(*reader, 0));
    }

    void aReadThatFails()
    {
        const auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        // The system reads no bytes from a folder.
        reader->add(1, ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC), Limit);
        QVERIFY(hasResult(*reader));
        const auto result = reader->takeResult();
        QVERIFY(result);
        QVERIFY(result->end == End::Failed);
        QCOMPARE(result->error, EISDIR);
        QCOMPARE(result->data, QByteArray());
    }

    void eachReadHasItsLimit()
    {
        const auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        for (const qint64 limit : {4, 5}) {
            const Ends pipe = makePipe();
            QCOMPARE(::write(pipe.write, "words", 5), ssize_t(5));
            ::close(pipe.write);
            reader->add(quint64(limit), pipe.read, limit);
        }
        for (int i = 0; i < 2; ++i) {
            QVERIFY(hasResult(*reader));
            const auto result = reader->takeResult();
            QVERIFY(result);
            QVERIFY(result->end == (result->id == 5 ? End::Complete : End::TooLarge));
        }
    }

    void aCanceledRead()
    {
        const int files = openFiles();
        const auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        const Ends silent = makePipe();
        const Ends other = makePipe();
        reader->add(1, silent.read, Limit);
        reader->add(2, other.read, Limit);
        QVERIFY(!isUnread(silent.write, 0));
        reader->cancel(1);
        reader->cancel(1);
        reader->cancel(7);
        QVERIFY(isUnread(silent.write));
        QCOMPARE(::write(other.write, "words", 5), ssize_t(5));
        ::close(other.write);
        ::close(silent.write);
        QVERIFY(hasResult(*reader));
        const auto result = reader->takeResult();
        QVERIFY(result);
        QCOMPARE(result->id, quint64(2));
        QCOMPARE(result->data, QByteArray("words"));
        QVERIFY(!hasResult(*reader, 0));
        // The two files of the reader stay.
        QCOMPARE(openFiles(), files + 2);
    }

    void aReadCanceledAtOnce()
    {
        const auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        for (quint64 id = 1; id <= 500; ++id) {
            const Ends pipe = makePipe();
            reader->add(id, pipe.read, Limit);
            reader->cancel(id);
            QVERIFY(isUnread(pipe.write));
            ::close(pipe.write);
        }
        QVERIFY(!hasResult(*reader, 0));
    }

    void aResultThatNobodyTakes()
    {
        const int files = openFiles();
        auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        const Ends pipe = makePipe();
        ::close(pipe.write);
        reader->add(1, pipe.read, Limit);
        QVERIFY(hasResult(*reader));
        reader.reset();
        QCOMPARE(openFiles(), files);
    }

    /// Reads start and end while the results of others are taken.
    void manyReads()
    {
        constexpr quint64 Count = 2000;
        const auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        QSet<quint64> ids;
        const auto take = [&] {
            const auto result = reader->takeResult();
            if (result && result->end == End::Complete && result->data == QByteArray::number(result->id)) {
                ids.insert(result->id);
            }
        };
        for (quint64 id = 1; id <= Count; ++id) {
            const Ends pipe = makePipe();
            QVERIFY(pipe.read >= 0);
            const QByteArray content = QByteArray::number(id);
            QCOMPARE(::write(pipe.write, content.constData(), static_cast<std::size_t>(content.size())),
                     ssize_t(content.size()));
            ::close(pipe.write);
            reader->add(id, pipe.read, Limit);
            take();
            // The system has a limit of open files.
            while (id - quint64(ids.size()) > 100 && hasResult(*reader)) {
                take();
            }
        }
        while (quint64(ids.size()) < Count && hasResult(*reader)) {
            take();
        }
        QCOMPARE(quint64(ids.size()), Count);
        QVERIFY(!hasResult(*reader, 0));
    }

    void anEndRightAfterTheStart()
    {
        const int files = openFiles();
        for (int i = 0; i < 200; ++i) {
            const Ends pipe = makePipe();
            auto reader = ClipboardPipeReader::create();
            QVERIFY(reader);
            reader->add(1, pipe.read, Limit);
            reader.reset();
            ::close(pipe.write);
        }
        QCOMPARE(openFiles(), files);
    }

    /// With a limit of no open files, the system refuses to wait for a file.
    void aSystemThatCannotWait()
    {
        const int files = openFiles();
        const std::array<Ends, 2> pipes{makePipe(), makePipe()};
        auto reader = ClipboardPipeReader::create();
        QVERIFY(reader);
        rlimit before{};
        QCOMPARE(::getrlimit(RLIMIT_NOFILE, &before), 0);
        const auto restore = qScopeGuard([&before] {
            ::setrlimit(RLIMIT_NOFILE, &before);
        });
        rlimit none = before;
        none.rlim_cur = 0;
        QCOMPARE(::setrlimit(RLIMIT_NOFILE, &none), 0);
        // The second one comes while the thread already cannot wait.
        for (const Ends& pipe : pipes) {
            reader->add(quint64(pipe.read), pipe.read, Limit);
            std::optional<ClipboardPipeReader::Result> result;
            const QDeadlineTimer limit(std::chrono::seconds(20));
            while (!(result = reader->takeResult()) && !limit.hasExpired()) {
                std::this_thread::yield();
            }
            QVERIFY(result);
            QCOMPARE(result->id, quint64(pipe.read));
            QVERIFY(result->end == End::Failed);
            QCOMPARE(result->error, EINVAL);
        }
        QElapsedTimer time;
        time.start();
        reader.reset();
        QVERIFY(time.elapsed() < 10000);
        QCOMPARE(::setrlimit(RLIMIT_NOFILE, &before), 0);
        for (const Ends& pipe : pipes) {
            ::close(pipe.write);
        }
        QCOMPARE(openFiles(), files);
    }
};

QTEST_GUILESS_MAIN(TestClipboardPipeReader)

#include "test_clipboardpipereader.moc"
