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

#include <array>
#include <cerrno>
#include <chrono>
#include <optional>
#include <thread>

using PhosphorWayland::ClipboardPipeReader;
using End = ClipboardPipeReader::End;

namespace {

constexpr qint64 Limit = 1000;

struct Ends
{
    int read = -1;
    int write = -1;
};

Ends makePipe()
{
    std::array<int, 2> fds{-1, -1};
    if (::pipe2(fds.data(), O_CLOEXEC) != 0) {
        return {};
    }
    ::fcntl(fds[0], F_SETFL, O_NONBLOCK);
    return {fds[0], fds[1]};
}

bool hasResult(const ClipboardPipeReader& reader, int milliseconds = 20000)
{
    pollfd ready{.fd = reader.resultFd(), .events = POLLIN, .revents = 0};
    return ::poll(&ready, 1, milliseconds) == 1;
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
        const auto reader = ClipboardPipeReader::create(Limit);
        QVERIFY(reader);
        QVERIFY(!hasResult(*reader, 0));
        QVERIFY(!reader->takeResult());
        const Ends pipe = makePipe();
        const QByteArray content(size, 'a');
        QCOMPARE(::write(pipe.write, content.constData(), static_cast<std::size_t>(size)), ssize_t(size));
        ::close(pipe.write);
        reader->add(7, pipe.read);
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
        const auto reader = ClipboardPipeReader::create(Limit);
        QVERIFY(reader);
        // The system reads no bytes from a folder.
        reader->add(1, ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        QVERIFY(hasResult(*reader));
        const auto result = reader->takeResult();
        QVERIFY(result);
        QVERIFY(result->end == End::Failed);
        QCOMPARE(result->error, EISDIR);
        QCOMPARE(result->data, QByteArray());
    }

    void aResultThatNobodyTakes()
    {
        const int files = openFiles();
        auto reader = ClipboardPipeReader::create(Limit);
        QVERIFY(reader);
        const Ends pipe = makePipe();
        ::close(pipe.write);
        reader->add(1, pipe.read);
        QVERIFY(hasResult(*reader));
        reader.reset();
        QCOMPARE(openFiles(), files);
    }

    /// Reads start and end while the results of others are taken.
    void manyReads()
    {
        constexpr quint64 Count = 2000;
        const auto reader = ClipboardPipeReader::create(Limit);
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
            reader->add(id, pipe.read);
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
            auto reader = ClipboardPipeReader::create(Limit);
            QVERIFY(reader);
            reader->add(1, pipe.read);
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
        auto reader = ClipboardPipeReader::create(Limit);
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
            reader->add(quint64(pipe.read), pipe.read);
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
