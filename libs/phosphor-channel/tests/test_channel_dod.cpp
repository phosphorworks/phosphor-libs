// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorChannel/Handshake.h>
#include <PhosphorChannel/Ring.h>
#include <PhosphorChannel/Stream.h>

#include <QByteArray>
#include <QTest>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <thread>

#include <sys/socket.h>
#include <unistd.h>

#if defined(__linux__) && !defined(Q_MOC_RUN) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)       \
    && !defined(__SANITIZE_MEMORY__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)          \
    && !__has_feature(leak_sanitizer)
#define PHOSPHOR_CHANNEL_ALLOC_INTERPOSE 1
#endif
#else
#define PHOSPHOR_CHANNEL_ALLOC_INTERPOSE 1
#endif
#endif

#if defined(PHOSPHOR_CHANNEL_ALLOC_INTERPOSE)
#include <dlfcn.h>

namespace {

using MallocFn = void* (*)(size_t);
using CallocFn = void* (*)(size_t, size_t);
using ReallocFn = void* (*)(void*, size_t);
using FreeFn = void (*)(void*);
using PosixMemalignFn = int (*)(void**, size_t, size_t);
using AlignedAllocFn = void* (*)(size_t, size_t);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;

std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

alignas(std::max_align_t) unsigned char g_bootstrapBuf[65536];
std::atomic<size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
    return addr >= base && addr < base + sizeof(g_bootstrapBuf);
}

void* bootstrapAlloc(size_t size, size_t align = alignof(std::max_align_t)) noexcept
{
    if (align == 0 || (align & (align - 1)) != 0) {
        return nullptr;
    }
    if (align < alignof(std::max_align_t)) {
        align = alignof(std::max_align_t);
    }
    if (size == 0) {
        size = 1;
    }
    const auto base = reinterpret_cast<uintptr_t>(g_bootstrapBuf);
    size_t cur = g_bootstrapOffset.load(std::memory_order_relaxed);
    for (;;) {
        const uintptr_t addr = base + cur;
        const size_t mask = align - 1;
        if (addr > UINTPTR_MAX - mask) {
            return nullptr;
        }
        const uintptr_t alignedAddr = (addr + mask) & ~static_cast<uintptr_t>(mask);
        const size_t alignedOffset = static_cast<size_t>(alignedAddr - base);
        if (alignedOffset > sizeof(g_bootstrapBuf) || size > sizeof(g_bootstrapBuf) - alignedOffset) {
            return nullptr;
        }
        const size_t next = alignedOffset + size;
        if (g_bootstrapOffset.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return g_bootstrapBuf + alignedOffset;
        }
    }
}

void resolveAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
        return;
    }
    if (t_resolving) {
        return;
    }
    t_resolving = true;
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        g_realMalloc = reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc"));
        g_realCalloc = reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc"));
        g_realRealloc = reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree || !g_realPosixMemalign
            || !g_realAlignedAlloc) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
    t_resolving = false;
}

__attribute__((constructor(101))) void initAllocInterposer() noexcept
{
    resolveAllocators();
}

thread_local int t_trackDepth = 0;
thread_local std::size_t t_mallocAllocs = 0;
thread_local std::size_t t_newAllocs = 0;

void recordMalloc() noexcept
{
    if (t_trackDepth > 0) {
        ++t_mallocAllocs;
    }
}

void recordNew() noexcept
{
    if (t_trackDepth > 0) {
        ++t_newAllocs;
    }
}

void* checkedMalloc(size_t size, bool countAsNew) noexcept
{
    if (t_resolving) {
        return bootstrapAlloc(size);
    }
    resolveAllocators();
    if (countAsNew) {
        recordNew();
    } else {
        recordMalloc();
    }
    return g_realMalloc(size);
}

int checkedPosixMemalign(void** memptr, size_t alignment, size_t size, bool countAsNew) noexcept
{
    if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
        return EINVAL;
    }
    if (t_resolving) {
        void* p = bootstrapAlloc(size, alignment);
        if (!p) {
            return ENOMEM;
        }
        *memptr = p;
        return 0;
    }
    resolveAllocators();
    if (countAsNew) {
        recordNew();
    } else {
        recordMalloc();
    }
    return g_realPosixMemalign(memptr, alignment, size);
}

struct ScopedAllocCounter
{
    ScopedAllocCounter() noexcept
        : m_startMalloc(t_mallocAllocs)
        , m_startNew(t_newAllocs)
    {
        ++t_trackDepth;
    }
    ~ScopedAllocCounter() noexcept
    {
        --t_trackDepth;
    }
    ScopedAllocCounter(const ScopedAllocCounter&) = delete;
    ScopedAllocCounter& operator=(const ScopedAllocCounter&) = delete;

    std::size_t mallocAllocs() const noexcept
    {
        return t_mallocAllocs - m_startMalloc;
    }
    std::size_t newAllocs() const noexcept
    {
        return t_newAllocs - m_startNew;
    }
    std::size_t totalAllocs() const noexcept
    {
        return mallocAllocs() + newAllocs();
    }

private:
    std::size_t m_startMalloc;
    std::size_t m_startNew;
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(size_t size) noexcept
{
    return checkedMalloc(size, false);
}

__attribute__((visibility("default"))) void* calloc(size_t nmemb, size_t size) noexcept
{
    if (t_resolving) {
        if (nmemb != 0 && size > SIZE_MAX / nmemb) {
            return nullptr;
        }
        const size_t total = nmemb * size;
        void* p = bootstrapAlloc(total);
        if (p) {
            std::memset(p, 0, total);
        }
        return p;
    }
    resolveAllocators();
    recordMalloc();
    return g_realCalloc(nmemb, size);
}

__attribute__((visibility("default"))) void* realloc(void* ptr, size_t size) noexcept
{
    if (t_resolving) {
        if (size == 0) {
            return nullptr;
        }
        void* p = bootstrapAlloc(size);
        if (p && ptr && isBootstrapPtr(ptr)) {
            const auto src = reinterpret_cast<uintptr_t>(ptr);
            const auto dst = reinterpret_cast<uintptr_t>(p);
            const size_t avail = (dst > src) ? static_cast<size_t>(dst - src) : 0;
            const size_t copySize = (avail < size) ? avail : size;
            if (copySize > 0) {
                std::memmove(p, ptr, copySize);
            }
        }
        return p;
    }
    resolveAllocators();
    if (isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        recordMalloc();
        void* p = g_realMalloc(size);
        if (p) {
            const auto src = reinterpret_cast<uintptr_t>(ptr);
            const auto end = reinterpret_cast<uintptr_t>(g_bootstrapBuf + sizeof(g_bootstrapBuf));
            const size_t avail = static_cast<size_t>(end - src);
            std::memcpy(p, ptr, avail < size ? avail : size);
        }
        return p;
    }
    if (size > 0) {
        recordMalloc();
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (t_resolving) {
        return;
    }
    resolveAllocators();
    g_realFree(ptr);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, size_t alignment, size_t size) noexcept
{
    return checkedPosixMemalign(memptr, alignment, size, false);
}

__attribute__((visibility("default"))) void* aligned_alloc(size_t alignment, size_t size) noexcept
{
    if (t_resolving) {
        return bootstrapAlloc(size, alignment);
    }
    resolveAllocators();
    recordMalloc();
    return g_realAlignedAlloc(alignment, size);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (void* p = checkedMalloc(size == 0 ? 1 : size, true)) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size == 0 ? 1 : size, true);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size == 0 ? 1 : size, true);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    void* p = nullptr;
    const size_t a = static_cast<size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<size_t>(align);
    if (checkedPosixMemalign(&p, a, size == 0 ? 1 : size, true) == 0 && p) {
        return p;
    }
    std::abort();
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    void* p = nullptr;
    const size_t a = static_cast<size_t>(align) < sizeof(void*) ? sizeof(void*) : static_cast<size_t>(align);
    if (checkedPosixMemalign(&p, a, size == 0 ? 1 : size, true) == 0) {
        return p;
    }
    return nullptr;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t&) noexcept
{
    return ::operator new(size, align, std::nothrow);
}

__attribute__((visibility("default"))) void operator delete(void* p) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::size_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::size_t, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::size_t, std::align_val_t) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
    std::free(p);
}

__attribute__((visibility("default"))) void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
    std::free(p);
}

#endif // PHOSPHOR_CHANNEL_ALLOC_INTERPOSE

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

void exchange(Stream& a, Stream& b)
{
    a.writable();
    b.readable();
    b.writable();
    a.readable();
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
        exchange(a, b);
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
        exchange(sender, receiver);
    }
    return writer->maxFrame() > 0 && receiver.reader(id) != nullptr;
}

} // namespace

class TestPhosphorChannelDod : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void streamSortedIdsRoundRobinAndReopen()
    {
        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        Stream::Options opts;
        opts.window = 64 * 1024;
        opts.fragment = 1024;
        Stream sender(fds[0], fds[0], opts);
        Stream receiver(fds[1], fds[1], opts);
        QVERIFY(pumpUntilReady(sender, receiver));

        // Open non-contiguous channel IDs out of order to test sorted parallel arrays.
        const std::array<std::uint32_t, 8> ids = {300, 7, 1024, 0, 55, 12, 999, 3};
        std::array<StreamWriter*, 8> writers{};
        std::string err;
        for (std::size_t i = 0; i < ids.size(); ++i) {
            writers[i] = sender.openWriter(ids[i], "dod.v1", &err);
            QVERIFY2(writers[i] != nullptr, err.c_str());
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            QVERIFY(pumpUntilChannelReady(sender, receiver, writers[i], ids[i]));
        }

        // Send multi-fragment frames across all channels to exercise sorted m_sending round-robin.
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const std::string body(2500, static_cast<char>('A' + i));
            QCOMPARE(writers[i]->tryWrite(body), WriteResult::Written);
        }

        std::array<bool, 8> received{};
        int remaining = 8;
        std::string frame;
        for (int round = 0; round < MaxPumpRounds && remaining > 0; ++round) {
            QVERIFY(sender.open());
            QVERIFY(receiver.open());
            exchange(sender, receiver);
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (received[i]) {
                    continue;
                }
                StreamReader* const r = receiver.reader(ids[i]);
                QVERIFY(r != nullptr);
                const ReadResult res = r->read(frame);
                QVERIFY(res != ReadResult::Corrupt);
                if (res == ReadResult::Frame) {
                    QCOMPARE(frame, std::string(2500, static_cast<char>('A' + i)));
                    received[i] = true;
                    --remaining;
                }
            }
        }
        QCOMPARE(remaining, 0);

        // Close and release a channel whose credit may still be queued, then reopen the same ID
        // and verify end-to-end delivery over the replaced slot.
        writers[0]->close();
        StreamReader* const r0 = receiver.reader(ids[0]);
        QVERIFY(r0 != nullptr);
        bool closed = false;
        for (int round = 0; round < MaxPumpRounds && !closed; ++round) {
            QVERIFY(sender.open());
            QVERIFY(receiver.open());
            const ReadResult res = r0->read(frame);
            QVERIFY(res != ReadResult::Corrupt);
            if (res == ReadResult::Closed) {
                closed = true;
                break;
            }
            exchange(sender, receiver);
        }
        QVERIFY(closed);

        StreamWriter* reopened = nullptr;
        for (int round = 0; round < MaxPumpRounds && reopened == nullptr; ++round) {
            QVERIFY(sender.open());
            QVERIFY(receiver.open());
            reopened = sender.openWriter(ids[0], "dod.v2", &err);
            if (reopened == nullptr) {
                exchange(sender, receiver);
            }
        }
        QVERIFY2(reopened != nullptr, err.c_str());
        QVERIFY(sender.openWriter(ids[0], "dod.v3", &err) == nullptr);

        bool reopenedReady = false;
        for (int round = 0; round < MaxPumpRounds; ++round) {
            StreamReader* const newReader = receiver.reader(ids[0]);
            if (reopened->maxFrame() > 0 && newReader != nullptr && newReader->codec() == "dod.v2") {
                reopenedReady = true;
                break;
            }
            QVERIFY(sender.open());
            QVERIFY(receiver.open());
            exchange(sender, receiver);
        }
        QVERIFY(reopenedReady);

        QCOMPARE(reopened->tryWrite("reopened-payload"), WriteResult::Written);
        bool gotReopened = false;
        for (int round = 0; round < MaxPumpRounds && !gotReopened; ++round) {
            exchange(sender, receiver);
            const ReadResult res = receiver.reader(ids[0])->read(frame);
            QVERIFY(res != ReadResult::Corrupt);
            if (res == ReadResult::Frame) {
                QCOMPARE(frame, std::string("reopened-payload"));
                gotReopened = true;
            }
        }
        QVERIFY(gotReopened);
    }

    void frameRingRetentionCapAndShrink()
    {
        detail::FrameRing ring;
        // Grow past the 64-slot shrink threshold with empty frames, then drain to verify shrink.
        for (int i = 0; i < 80; ++i) {
            ring.pushBack(std::string_view());
        }
        QVERIFY(ring.slots.size() > detail::FrameRing::ShrinkThresholdSlots);
        while (!ring.empty()) {
            ring.popFront(64 * 1024, 256 * 1024);
        }
        QCOMPARE(ring.slots.size(), detail::FrameRing::InitialSlots);
        QCOMPARE(ring.retainedBytes, std::size_t{0});

        // Push 20 frames of 32 KiB each (640 KiB total) and verify total idle retention stays <= 256 KiB.
        const std::string chunk32k(32 * 1024, 'k');
        for (int i = 0; i < 20; ++i) {
            ring.pushBack(chunk32k);
        }
        while (!ring.empty()) {
            QCOMPARE(ring.front().size(), chunk32k.size());
            ring.popFront(64 * 1024, 256 * 1024);
        }
        QVERIFY(ring.retainedBytes > 0);
        QVERIFY(ring.retainedBytes <= 256 * 1024);

        // A frame larger than the 64 KiB per-slot cap is released on pop.
        ring.clearAndRelease();
        const std::string chunk100k(100 * 1024, 'b');
        ring.pushBack(chunk100k);
        QCOMPARE(ring.front().size(), chunk100k.size());
        ring.popFront(64 * 1024, 256 * 1024);
        QCOMPARE(ring.retainedBytes, std::size_t{0});
    }

    void handshakeMaxCodecStackBuffer()
    {
        const std::string maxCodec(MaxCodecBytes, 'c');
        std::string err;
        auto writer = RingWriter::create(16 * 1024, maxCodec, &err);
        QVERIFY2(writer != nullptr, err.c_str());

        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        FdGuard fd0(fds[0]);
        FdGuard fd1(fds[1]);

        std::unique_ptr<RingReader> reader;
        std::string acceptErr;
        std::thread accepter([&] {
            AcceptOptions opts;
            opts.codecs = {maxCodec};
            reader = acceptRing(fd1.fd, opts, 5000, &acceptErr);
        });
        const bool offered = offerRing(fd0.fd, *writer, 5000, &err);
        accepter.join();
        QVERIFY2(offered, err.c_str());
        QVERIFY2(reader != nullptr, acceptErr.c_str());
        QCOMPARE(reader->codec(), maxCodec);
    }

    void hotPathsZeroHeapAllocations()
    {
#if defined(PHOSPHOR_CHANNEL_ALLOC_INTERPOSE)
        int fds[2] = {-1, -1};
        QVERIFY(makeSocketPair(fds));
        Stream::Options opts;
        opts.window = 256 * 1024;
        opts.fragment = 16 * 1024;
        Stream sender(fds[0], fds[0], opts);
        Stream receiver(fds[1], fds[1], opts);
        QVERIFY(pumpUntilReady(sender, receiver));

        // Positive control 1: cross-DSO operator new inside libPhosphorChannel.so.
        {
            std::string err;
            StreamWriter* w = nullptr;
            std::size_t newCount = 0;
            {
                ScopedAllocCounter counter;
                w = sender.openWriter(0, "p.v1", &err);
                newCount = counter.newAllocs();
            }
            QVERIFY2(w != nullptr, err.c_str());
            QVERIFY2(newCount > 0, "Expected cross-DSO operator new inside libPhosphorChannel.so to be observed");
        }

        // Positive control 2: cross-DSO C malloc inside libQt6Core.so (QByteArray buffer allocation).
        {
            QByteArray probe;
            std::size_t mallocCount = 0;
            {
                ScopedAllocCounter counter;
                probe = QByteArray(128, 'p');
                mallocCount = counter.mallocAllocs();
            }
            QCOMPARE(probe.size(), qsizetype{128});
            QVERIFY2(mallocCount > 0, "Expected cross-DSO C malloc inside libQt6Core.so to be observed");
        }

        StreamWriter* const writer = sender.openWriter(1, "z.v1", nullptr);
        QVERIFY(writer != nullptr);
        QVERIFY(pumpUntilChannelReady(sender, receiver, writer, 1));
        StreamReader* const reader = receiver.reader(1);
        QVERIFY(reader != nullptr);

        // Warm up Stream buffers (m_out, m_in, m_events, m_creditDue, and FrameRing slot capacity).
        const std::string smallPayload("hello-world!");
        const std::string mediumPayload(512, 'z');
        std::string recvBuf;
        recvBuf.reserve(1024);
        for (int i = 0; i < 10; ++i) {
            QCOMPARE(writer->tryWrite(mediumPayload), WriteResult::Written);
            bool got = false;
            for (int round = 0; round < MaxPumpRounds && !got; ++round) {
                if (reader->read(recvBuf) == ReadResult::Frame) {
                    got = true;
                    break;
                }
                exchange(sender, receiver);
            }
            QVERIFY(got);
            exchange(sender, receiver);
        }

        // 1. Steady-state StreamWriter::tryWrite fast path (512-byte frames): 0 heap allocations on sender.
        std::size_t senderAllocs = 0;
        bool senderOk = true;
        for (int i = 0; i < 32 && senderOk; ++i) {
            {
                ScopedAllocCounter counter;
                senderOk = senderOk && (writer->tryWrite(mediumPayload) == WriteResult::Written);
                senderAllocs += counter.totalAllocs();
            }
            bool got = false;
            for (int round = 0; round < MaxPumpRounds && !got; ++round) {
                if (reader->read(recvBuf) == ReadResult::Frame) {
                    got = true;
                    break;
                }
                exchange(sender, receiver);
            }
            senderOk = senderOk && got;
            receiver.writable();
            {
                ScopedAllocCounter counter;
                senderOk = senderOk && sender.readable();
                senderAllocs += counter.totalAllocs();
            }
        }
        QVERIFY(senderOk);
        QCOMPARE(senderAllocs, std::size_t{0});

        // 2. End-to-end Stream roundtrip across both ends (512-byte and 12-byte frames):
        // FrameRing recycles string buffers up to 64 KiB for 0 heap allocations across 32 iterations.
        std::size_t streamRoundtripAllocs = 0;
        bool streamRoundtripOk = true;
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 32; ++i) {
                const std::string& p = (i % 2 == 0) ? mediumPayload : smallPayload;
                streamRoundtripOk = streamRoundtripOk && (writer->tryWrite(p) == WriteResult::Written);
                streamRoundtripOk = streamRoundtripOk && receiver.readable();
                streamRoundtripOk = streamRoundtripOk && (reader->read(recvBuf) == ReadResult::Frame);
                streamRoundtripOk = streamRoundtripOk && (recvBuf.size() == p.size());
                if (receiver.wantsWrite()) {
                    streamRoundtripOk = streamRoundtripOk && receiver.writable();
                    streamRoundtripOk = streamRoundtripOk && sender.readable();
                }
            }
            streamRoundtripAllocs = counter.totalAllocs();
        }
        QVERIFY(streamRoundtripOk);
        QCOMPARE(streamRoundtripAllocs, std::size_t{0});

        // 3. Steady-state RingWriter + RingReader (512-byte frames): 0 heap allocations.
        std::string err;
        auto ringWriter = RingWriter::create(64 * 1024, "ring.v1", &err);
        QVERIFY2(ringWriter != nullptr, err.c_str());
        int ringFds[2] = {-1, -1};
        QVERIFY(makeSocketPair(ringFds));
        FdGuard rfd0(ringFds[0]);
        FdGuard rfd1(ringFds[1]);

        std::unique_ptr<RingReader> ringReader;
        std::string acceptErr;
        std::thread accepter([&] {
            AcceptOptions aopts;
            aopts.codecs = {"ring.v1"};
            ringReader = acceptRing(rfd1.fd, aopts, 5000, &acceptErr);
        });
        const bool offered = offerRing(rfd0.fd, *ringWriter, 5000, &err);
        accepter.join();
        QVERIFY2(offered, err.c_str());
        QVERIFY2(ringReader != nullptr, acceptErr.c_str());

        std::string ringRecvBuf;
        ringRecvBuf.reserve(mediumPayload.size());
        std::size_t ringAllocs = 0;
        bool ringOk = true;
        {
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                ringOk = ringOk && (ringWriter->tryWrite(mediumPayload) == WriteResult::Written);
                ringOk = ringOk && (ringReader->read(ringRecvBuf) == ReadResult::Frame);
                ringOk = ringOk && (ringRecvBuf.size() == mediumPayload.size());
            }
            ringAllocs = counter.totalAllocs();
        }
        QVERIFY(ringOk);
        QCOMPARE(ringAllocs, std::size_t{0});
#else
        QSKIP("Allocator interposition is disabled under sanitizers or non-Linux targets");
#endif
    }
};

QTEST_GUILESS_MAIN(TestPhosphorChannelDod)

#include "test_channel_dod.moc"
