// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorChannel/Handshake.h>
#include <PhosphorChannel/Ring.h>
#include <PhosphorChannel/Stream.h>

#include <QTest>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include <sys/socket.h>
#include <unistd.h>

using namespace PhosphorChannel;

namespace {

constexpr int MaxPumpRounds = 10000;

struct FdGuard
{
    int fd = -1;
    ~FdGuard()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    explicit FdGuard(int value = -1)
        : fd(value)
    {
    }
};

bool makeSocketPair(int fds[2])
{
    return ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0;
}

bool pumpUntilReady(Stream& a, Stream& b)
{
    for (int round = 0; round < MaxPumpRounds; ++round) {
        if (a.ready() && b.ready()) {
            return true;
        }
        if (!a.open() || !b.open()) {
            return false;
        }
        a.writable();
        b.writable();
        a.readable();
        b.readable();
    }
    return a.ready() && b.ready();
}

bool pumpUntilChannelReady(Stream& sender, Stream& receiver, StreamWriter* writer, std::uint32_t id)
{
    for (int round = 0; round < MaxPumpRounds; ++round) {
        if (writer->maxFrame() > 0 && receiver.reader(id) != nullptr) {
            return true;
        }
        if (!sender.open() || !receiver.open()) {
            return false;
        }
        sender.writable();
        receiver.readable();
        receiver.writable();
        sender.readable();
    }
    return writer->maxFrame() > 0 && receiver.reader(id) != nullptr;
}

} // namespace

class TestPhosphorChannelBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void stream_roundtrip_singleChannel_256frames()
    {
        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        Stream::Options opts;
        opts.window = 256 * 1024;
        Stream sender(fds[0], fds[0], opts);
        Stream receiver(fds[1], fds[1], opts);
        QVERIFY(pumpUntilReady(sender, receiver));

        std::string err;
        StreamWriter* const writer = sender.openWriter(0, "bench.v1", &err);
        QVERIFY2(writer != nullptr, err.c_str());
        QVERIFY(pumpUntilChannelReady(sender, receiver, writer, 0));
        StreamReader* const reader = receiver.reader(0);
        QVERIFY(reader != nullptr);

        const std::string payload(512, 'x');
        std::string received;
        received.reserve(512);
        std::size_t totalBytes = 0;
        bool benchOk = true;

        QBENCHMARK {
            std::size_t bytes = 0;
            bool ok = true;
            for (int i = 0; i < 256 && ok; ++i) {
                for (int tries = 0; tries < MaxPumpRounds; ++tries) {
                    const WriteResult wr = writer->tryWrite(payload);
                    if (wr == WriteResult::Written) {
                        break;
                    }
                    if (wr != WriteResult::WouldBlock) {
                        ok = false;
                        break;
                    }
                    sender.writable();
                    receiver.readable();
                    while (reader->read(received) == ReadResult::Frame) {
                        bytes += received.size();
                    }
                    receiver.writable();
                    sender.readable();
                }
                if (!ok) {
                    break;
                }
                receiver.readable();
                while (reader->read(received) == ReadResult::Frame) {
                    bytes += received.size();
                }
                if (receiver.wantsWrite()) {
                    receiver.writable();
                    sender.readable();
                }
            }
            for (int tries = 0; tries < MaxPumpRounds && ok && bytes < 256 * payload.size(); ++tries) {
                if (!sender.open() || !receiver.open()) {
                    ok = false;
                    break;
                }
                sender.writable();
                receiver.readable();
                while (reader->read(received) == ReadResult::Frame) {
                    bytes += received.size();
                }
                receiver.writable();
                sender.readable();
            }
            totalBytes = bytes;
            benchOk = ok;
        }
        QVERIFY(benchOk);
        QCOMPARE(totalBytes, std::size_t{256} * payload.size());
    }

    void stream_multiplex_16channels_64frames()
    {
        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        Stream::Options opts;
        opts.window = 256 * 1024;
        Stream sender(fds[0], fds[0], opts);
        Stream receiver(fds[1], fds[1], opts);
        QVERIFY(pumpUntilReady(sender, receiver));

        constexpr std::uint32_t Channels = 16;
        std::array<StreamWriter*, Channels> writers{};
        std::string err;
        for (std::uint32_t c = 0; c < Channels; ++c) {
            writers[c] = sender.openWriter(c, "mux.v1", &err);
            QVERIFY2(writers[c] != nullptr, err.c_str());
        }
        for (std::uint32_t c = 0; c < Channels; ++c) {
            QVERIFY(pumpUntilChannelReady(sender, receiver, writers[c], c));
        }

        const std::string payload(256, 'm');
        std::string received;
        received.reserve(256);
        int totalFrames = 0;
        bool writesOk = true;

        QBENCHMARK {
            int got = 0;
            bool ok = true;
            for (int round = 0; round < 4 && ok; ++round) {
                for (std::uint32_t c = 0; c < Channels; ++c) {
                    if (writers[c]->tryWrite(payload) != WriteResult::Written) {
                        ok = false;
                        break;
                    }
                }
                for (int tries = 0; tries < MaxPumpRounds && ok && got < (round + 1) * static_cast<int>(Channels);
                     ++tries) {
                    if (!sender.open() || !receiver.open()) {
                        ok = false;
                        break;
                    }
                    sender.writable();
                    receiver.readable();
                    for (std::uint32_t c = 0; c < Channels; ++c) {
                        StreamReader* const r = receiver.reader(c);
                        while (r->read(received) == ReadResult::Frame) {
                            ++got;
                        }
                    }
                    receiver.writable();
                    sender.readable();
                }
            }
            totalFrames = got;
            writesOk = ok;
        }
        QVERIFY(writesOk);
        QCOMPARE(totalFrames, 64);
    }

    void stream_largeFrame_fragmented_16()
    {
        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        Stream::Options opts;
        opts.window = 256 * 1024;
        opts.fragment = 16 * 1024;
        Stream sender(fds[0], fds[0], opts);
        Stream receiver(fds[1], fds[1], opts);
        QVERIFY(pumpUntilReady(sender, receiver));

        std::string err;
        StreamWriter* const writer = sender.openWriter(0, "big.v1", &err);
        QVERIFY2(writer != nullptr, err.c_str());
        QVERIFY(pumpUntilChannelReady(sender, receiver, writer, 0));
        StreamReader* const reader = receiver.reader(0);
        QVERIFY(reader != nullptr);

        const std::string payload(48 * 1024, 'b');
        std::string received;
        received.reserve(payload.size());
        int totalFrames = 0;
        bool benchOk = true;

        QBENCHMARK {
            int got = 0;
            bool ok = true;
            for (int i = 0; i < 16 && ok; ++i) {
                for (int tries = 0; tries < MaxPumpRounds; ++tries) {
                    const WriteResult wr = writer->tryWrite(payload);
                    if (wr == WriteResult::Written) {
                        break;
                    }
                    if (wr != WriteResult::WouldBlock) {
                        ok = false;
                        break;
                    }
                    sender.writable();
                    receiver.readable();
                    while (reader->read(received) == ReadResult::Frame) {
                        ++got;
                    }
                    receiver.writable();
                    sender.readable();
                }
                for (int tries = 0; tries < MaxPumpRounds && ok && got <= i; ++tries) {
                    if (!sender.open() || !receiver.open()) {
                        ok = false;
                        break;
                    }
                    sender.writable();
                    receiver.readable();
                    while (reader->read(received) == ReadResult::Frame) {
                        ++got;
                    }
                    receiver.writable();
                    sender.readable();
                }
            }
            totalFrames = got;
            benchOk = ok;
        }
        QVERIFY(benchOk);
        QCOMPARE(totalFrames, 16);
    }

    void ring_roundtrip_1024frames()
    {
        std::string err;
        auto writer = RingWriter::create(64 * 1024, "ring.v1", &err);
        QVERIFY2(writer != nullptr, err.c_str());
        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        FdGuard fd0(fds[0]);
        FdGuard fd1(fds[1]);

        std::unique_ptr<RingReader> reader;
        std::string acceptErr;
        std::thread accepter([&] {
            AcceptOptions opts;
            opts.codecs = {"ring.v1"};
            reader = acceptRing(fd1.fd, opts, 5000, &acceptErr);
        });
        const bool offered = offerRing(fd0.fd, *writer, 5000, &err);
        accepter.join();
        QVERIFY2(offered, err.c_str());
        QVERIFY2(reader != nullptr, acceptErr.c_str());

        const std::string payload(512, 'r');
        std::string received;
        received.reserve(512);
        std::size_t totalBytes = 0;
        bool ringOk = true;

        QBENCHMARK {
            std::size_t bytes = 0;
            bool ok = true;
            for (int i = 0; i < 1024; ++i) {
                ok = ok && (writer->tryWrite(payload) == WriteResult::Written);
                ok = ok && (reader->read(received) == ReadResult::Frame);
                bytes += received.size();
            }
            totalBytes = bytes;
            ringOk = ok;
        }
        QVERIFY(ringOk);
        QCOMPARE(totalBytes, std::size_t{1024} * payload.size());
    }
};

QTEST_GUILESS_MAIN(TestPhosphorChannelBenchmark)

#include "test_channel_benchmark.moc"
