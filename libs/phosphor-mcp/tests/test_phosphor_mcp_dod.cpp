// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "mcptesthelpers.h"

#include <PhosphorMcp/McpCall.h>
#include <PhosphorMcp/McpProtocol.h>
#include <PhosphorMcp/McpResult.h>
#include <PhosphorMcp/McpServer.h>
#include <PhosphorMcp/McpTool.h>
#include <PhosphorMcp/McpTransport.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QTest>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#include <unistd.h>

#if !defined(Q_MOC_RUN)
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHORMCP_DOD_SANITIZER_ACTIVE 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHORMCP_DOD_SANITIZER_ACTIVE 1
#endif
#endif

#if !defined(Q_MOC_RUN) && !defined(PHOSPHORMCP_DOD_SANITIZER_ACTIVE) && (defined(__linux__) || defined(__GLIBC__))
#define PHOSPHORMCP_DOD_ALLOC_INTERPOSE 1
#include <dlfcn.h>
#endif

namespace {

thread_local int g_allocTrackDepth = 0;
thread_local std::uint64_t g_trackedNewAllocs = 0;
thread_local std::uint64_t g_trackedMallocAllocs = 0;

struct ScopedAllocCounter
{
    ScopedAllocCounter() noexcept
    {
        if (g_allocTrackDepth == 0) {
            g_trackedNewAllocs = 0;
            g_trackedMallocAllocs = 0;
        }
        ++g_allocTrackDepth;
    }
    ~ScopedAllocCounter() noexcept
    {
        --g_allocTrackDepth;
    }
    ScopedAllocCounter(const ScopedAllocCounter&) = delete;
    ScopedAllocCounter& operator=(const ScopedAllocCounter&) = delete;

    [[nodiscard]] std::uint64_t newAllocs() const noexcept
    {
        return g_trackedNewAllocs;
    }
    [[nodiscard]] std::uint64_t mallocAllocs() const noexcept
    {
        return g_trackedMallocAllocs;
    }
    [[nodiscard]] std::uint64_t totalAllocs() const noexcept
    {
        return g_trackedNewAllocs + g_trackedMallocAllocs;
    }
};

} // namespace

#if defined(PHOSPHORMCP_DOD_ALLOC_INTERPOSE)
namespace {

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);
using PosixMemalignFn = int (*)(void**, std::size_t, std::size_t);
using AlignedAllocFn = void* (*)(std::size_t, std::size_t);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;

// 0 = uninitialized, 1 = resolving, 2 = ready.
std::atomic<int> g_initState{0};
thread_local bool t_resolving = false;

constexpr std::size_t kBootstrapBytes = 65536;
alignas(std::max_align_t) unsigned char g_bootstrapArena[kBootstrapBytes];
std::atomic<std::size_t> g_bootstrapOffset{0};

bool isBootstrapPtr(const void* p) noexcept
{
    const auto addr = reinterpret_cast<std::uintptr_t>(p);
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapArena);
    return addr >= base && addr < base + kBootstrapBytes;
}

void* bootstrapAlloc(std::size_t size, std::size_t align) noexcept
{
    if (align < alignof(std::max_align_t)) {
        align = alignof(std::max_align_t);
    }
    if ((align & (align - 1)) != 0) {
        return nullptr;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapArena);
    std::size_t cur = g_bootstrapOffset.load(std::memory_order_relaxed);
    for (;;) {
        const std::uintptr_t addr = base + cur;
        const std::size_t rem = static_cast<std::size_t>(addr & (align - 1));
        const std::size_t pad = rem == 0 ? 0 : (align - rem);
        if (pad > kBootstrapBytes - cur) {
            return nullptr;
        }
        const std::size_t aligned = cur + pad;
        if (size > kBootstrapBytes - aligned) {
            return nullptr;
        }
        if (g_bootstrapOffset.compare_exchange_weak(cur, aligned + size, std::memory_order_relaxed)) {
            return g_bootstrapArena + aligned;
        }
    }
}

void resolveRealAllocators() noexcept
{
    if (g_initState.load(std::memory_order_acquire) == 2) {
        return;
    }
    int expected = 0;
    if (g_initState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        t_resolving = true;
        g_realMalloc = reinterpret_cast<MallocFn>(dlsym(RTLD_NEXT, "malloc"));
        g_realCalloc = reinterpret_cast<CallocFn>(dlsym(RTLD_NEXT, "calloc"));
        g_realRealloc = reinterpret_cast<ReallocFn>(dlsym(RTLD_NEXT, "realloc"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        t_resolving = false;
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree || !g_realPosixMemalign
            || !g_realAlignedAlloc) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) {
            if (t_resolving) {
                return;
            }
        }
    }
}

__attribute__((constructor(101))) void initAllocInterposer() noexcept
{
    resolveRealAllocators();
}

void* checkedMalloc(std::size_t size, bool countAsNew) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size == 0 ? 1 : size, alignof(std::max_align_t));
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        if (countAsNew) {
            ++g_trackedNewAllocs;
        } else {
            ++g_trackedMallocAllocs;
        }
    }
    return g_realMalloc(size == 0 ? 1 : size);
}

void* checkedAlignedAlloc(std::size_t alignment, std::size_t size, bool countAsNew) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size == 0 ? 1 : size, alignment);
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        if (countAsNew) {
            ++g_trackedNewAllocs;
        } else {
            ++g_trackedMallocAllocs;
        }
    }
    const std::size_t reqSize = size == 0 ? 1 : size;
    if (g_realPosixMemalign) {
        const std::size_t effAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
        void* p = nullptr;
        if (g_realPosixMemalign(&p, effAlign, reqSize) == 0) {
            return p;
        }
        return nullptr;
    }
    if (g_realAlignedAlloc) {
        return g_realAlignedAlloc(alignment, reqSize);
    }
    return g_realMalloc(reqSize);
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    return checkedMalloc(size, false);
}

__attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > std::numeric_limits<std::size_t>::max() / nmemb) {
                return nullptr;
            }
            const std::size_t total = nmemb * size;
            void* p = bootstrapAlloc(total == 0 ? 1 : total, alignof(std::max_align_t));
            if (p && total > 0) {
                std::memset(p, 0, total);
            }
            return p;
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        ++g_trackedMallocAllocs;
    }
    return g_realCalloc(nmemb, size);
}

__attribute__((visibility("default"))) void* realloc(void* ptr, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (size == 0) {
                return nullptr;
            }
            void* p = bootstrapAlloc(size, alignof(std::max_align_t));
            if (p && ptr && isBootstrapPtr(ptr)) {
                const auto src = static_cast<const unsigned char*>(ptr);
                const auto dst = static_cast<const unsigned char*>(p);
                const std::size_t avail = dst > src ? static_cast<std::size_t>(dst - src) : 0;
                const std::size_t copyLen = size < avail ? size : avail;
                if (copyLen > 0) {
                    std::memmove(p, ptr, copyLen);
                }
            }
            return p;
        }
        resolveRealAllocators();
    }
    if (ptr && isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (g_allocTrackDepth > 0) {
            ++g_trackedMallocAllocs;
        }
        void* p = g_realMalloc(size);
        if (p) {
            const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapArena);
            const auto off = reinterpret_cast<std::uintptr_t>(ptr) - base;
            const std::size_t avail = kBootstrapBytes - static_cast<std::size_t>(off);
            std::memcpy(p, ptr, size < avail ? size : avail);
        }
        return p;
    }
    if (g_allocTrackDepth > 0 && size > 0) {
        ++g_trackedMallocAllocs;
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void free(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        resolveRealAllocators();
    }
    g_realFree(ptr);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, std::size_t alignment,
                                                          std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
                return EINVAL;
            }
            void* p = bootstrapAlloc(size == 0 ? 1 : size, alignment);
            if (!p) {
                return ENOMEM;
            }
            *memptr = p;
            return 0;
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        ++g_trackedMallocAllocs;
    }
    return g_realPosixMemalign(memptr, alignment, size);
}

__attribute__((visibility("default"))) void* aligned_alloc(std::size_t alignment, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size == 0 ? 1 : size, alignment);
        }
        resolveRealAllocators();
    }
    if (g_allocTrackDepth > 0) {
        ++g_trackedMallocAllocs;
    }
    return g_realAlignedAlloc(alignment, size);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    void* p = checkedMalloc(size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    void* p = checkedMalloc(size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size, true);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return checkedMalloc(size, true);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t al)
{
    void* p = checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t al)
{
    void* p = checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t al,
                                                          const std::nothrow_t&) noexcept
{
    return checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t al,
                                                            const std::nothrow_t&) noexcept
{
    return checkedAlignedAlloc(static_cast<std::size_t>(al), size, true);
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, const std::nothrow_t&) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, const std::nothrow_t&) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t,
                                                              const std::nothrow_t&) noexcept
{
    free(ptr);
}
#endif

using namespace PhosphorMcp;
using namespace PhosphorMcpTests;

namespace {

QJsonObject makeToolsCallRequest(const QJsonValue& id, const QString& toolName, const QJsonObject& args = {})
{
    return QJsonObject{
        {QLatin1StringView("jsonrpc"), QStringLiteral("2.0")},
        {QLatin1StringView("id"), id},
        {QLatin1StringView("method"), QStringLiteral("tools/call")},
        {QLatin1StringView("params"),
         QJsonObject{
             {QLatin1StringView("name"), toolName},
             {QLatin1StringView("arguments"), args},
             {QLatin1StringView("_meta"),
              QJsonObject{
                  {MetaProtocolVersion, ProtocolVersion},
                  {MetaClientCapabilities, QJsonObject()},
              }},
         }},
    };
}

} // namespace

class TestPhosphorMcpDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void toolIsValidNameBoundariesAndZeroAlloc()
    {
        QVERIFY(!McpTool::isValidName(QString()));
        QVERIFY(McpTool::isValidName(QStringLiteral("a")));
        QVERIFY(McpTool::isValidName(QStringLiteral("AZaz09_.-")));
        QVERIFY(McpTool::isValidName(QString(128, QLatin1Char('x'))));
        QVERIFY(!McpTool::isValidName(QString(129, QLatin1Char('x'))));
        QVERIFY(!McpTool::isValidName(QStringLiteral("bad space")));
        QVERIFY(!McpTool::isValidName(QStringLiteral("bad/slash")));
        QVERIFY(!McpTool::isValidName(QStringLiteral("bad\n")));
        QVERIFY(!McpTool::isValidName(QStringLiteral("bad\u00e9")));

#if defined(PHOSPHORMCP_DOD_ALLOC_INTERPOSE)
        // Positive control 1: verify C++ operator new inside libPhosphorMcp.so
        // routes through our interposer (McpServer constructor calls make_unique<Private>()).
        {
            ScopedAllocCounter probeNew;
            McpServer probeServer;
            QVERIFY(probeNew.newAllocs() > 0);
            QVERIFY(!probeServer.isRunning());
        }
        // Positive control 2: verify C malloc inside libPhosphorMcp.so routes
        // through our interposer (McpTool::toJson() allocates QJsonObject storage).
        {
            const McpTool probeTool(QStringLiteral("probe_tool"));
            ScopedAllocCounter probeMalloc;
            const QJsonObject json = probeTool.toJson();
            QVERIFY(probeMalloc.mallocAllocs() > 0);
            QVERIFY(!json.isEmpty());
        }

        const QString validName = QStringLiteral("alpha.beta-gamma_0123456789");
        const QString invalidName = QStringLiteral("alpha/beta");
        const QString maxLenName(128, QLatin1Char('z'));

        ScopedAllocCounter counter;
        int sink = 0;
        for (int i = 0; i < 128; ++i) {
            sink += McpTool::isValidName(validName) ? 1 : 0;
            sink += McpTool::isValidName(invalidName) ? 0 : 1;
            sink += McpTool::isValidName(maxLenName) ? 1 : 0;
        }
        QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
        QCOMPARE(sink, 128 * 3);
#endif
    }

    void transportCursorPipeliningAndQueueCompaction()
    {
        Peer peer;
        QVERIFY(peer.isValid());
        McpTransport transport(peer.serverFd(), peer.serverFd());
        transport.setMaxLineBytes(64);
        QVERIFY(transport.open());

        QList<QByteArray> received;
        int tooLongCount = 0;
        connect(&transport, &McpTransport::lineReceived, this, [&received](const QByteArray& line) {
            received.append(line);
        });
        connect(&transport, &McpTransport::lineTooLong, this, [&tooLongCount] {
            ++tooLongCount;
        });

        // Interleave normal LF, CRLF, and an oversized line in one burst to
        // exercise m_inputOffset cursor advancement, trimming, and reset.
        QByteArray burst;
        for (int i = 0; i < 40; ++i) {
            burst.append("line-" + QByteArray::number(i) + (i % 2 == 0 ? "\n" : "\r\n"));
        }
        burst.append(QByteArray(80, 'X') + "\n");
        for (int i = 40; i < 80; ++i) {
            burst.append("line-" + QByteArray::number(i) + "\n");
        }
        QVERIFY(peer.sendRaw(burst));
        QVERIFY(spinUntil([&] {
            return received.size() == 80 && tooLongCount == 1;
        }));
        QCOMPARE(received.size(), 80);
        QCOMPARE(tooLongCount, 1);
        for (int i = 0; i < 80; ++i) {
            QCOMPARE(received.at(i), "line-" + QByteArray::number(i));
        }

        // Send a chunk with a complete line followed by a short trailing partial
        // line so m_inputOffset >= m_input.size() / 2 triggers mid-buffer
        // compaction in onReadable() when the second chunk completes it.
        received.clear();
        QVERIFY(peer.sendRaw("prefix-line-with-more-bytes-than-tail\npart-"));
        QVERIFY(spinUntil([&] {
            return received.size() == 1;
        }));
        QCOMPARE(received.at(0), QByteArray("prefix-line-with-more-bytes-than-tail"));
        QVERIFY(peer.sendRaw("completed\n"));
        QVERIFY(spinUntil([&] {
            return received.size() == 2;
        }));
        QCOMPARE(received.at(1), QByteArray("part-completed"));

        // Queue > 64 uniquely tagged 4 KiB lines so the socket send buffer fills
        // and m_queueHead advances past the compaction threshold (>= 32) on flush.
        constexpr int WriteCount = 80;
        QList<QByteArray> expectedLines;
        expectedLines.reserve(WriteCount);
        for (int i = 0; i < WriteCount; ++i) {
            const QByteArray tag = QByteArray::number(i).rightJustified(4, '0') + ":";
            const QByteArray line = tag + QByteArray(4096 - tag.size(), char('A' + (i % 26)));
            expectedLines.append(line);
            QVERIFY(transport.writeLine(line));
        }
        QVERIFY(transport.pendingWriteBytes() > 0);

        QByteArray rawOut;
        const qint64 expectedBytes = qint64(WriteCount) * (4096 + 1);
        QVERIFY(spinUntil([&] {
            char buf[65536];
            const ssize_t got = ::read(peer.clientFd(), buf, sizeof(buf));
            if (got > 0) {
                rawOut.append(buf, got);
            }
            return rawOut.size() == expectedBytes && transport.pendingWriteBytes() == 0;
        }));
        QCOMPARE(rawOut.size(), expectedBytes);
        QCOMPARE(transport.pendingWriteBytes(), qint64(0));
        qsizetype pos = 0;
        for (int i = 0; i < WriteCount; ++i) {
            const qsizetype nl = rawOut.indexOf('\n', pos);
            QVERIFY(nl >= pos);
            QCOMPARE(rawOut.mid(pos, nl - pos), expectedLines.at(i));
            pos = nl + 1;
        }
        QCOMPARE(pos, rawOut.size());

        transport.close();
    }

    void serverRequestIdKeyAndCachedResultMeta()
    {
        Peer peer;
        QVERIFY(peer.isValid());
        McpServer server;
        server.setServerInfo(QStringLiteral("dod-srv"), QStringLiteral("1.0"));

        std::vector<McpCall> heldCalls;
        McpTool holdTool(QStringLiteral("hold"));
        QVERIFY(server.addTool(holdTool, [&heldCalls](McpCall call) {
            heldCalls.push_back(std::move(call));
        }));

        McpTool nonFiniteTool(QStringLiteral("nf"));
        QVERIFY(server.addTool(nonFiniteTool, [](McpCall call) {
            call.finish(McpResult::structured(QJsonObject{
                {QLatin1StringView("ok"), 1.5},
                {QLatin1StringView("bad"), std::numeric_limits<double>::quiet_NaN()},
            }));
        }));

        QVERIFY(server.start(peer.serverFd(), peer.serverFd()));

        // Integer id 1, string id "1", and two 64-bit integer ids past 2^53
        // must all run concurrently without colliding in RequestIdKey.
        const qint64 bigA = (qint64(1) << 53);
        const qint64 bigB = (qint64(1) << 53) + 1;
        QVERIFY(peer.send(makeToolsCallRequest(qint64(1), QStringLiteral("hold"))));
        QVERIFY(peer.send(makeToolsCallRequest(QStringLiteral("1"), QStringLiteral("hold"))));
        QVERIFY(peer.send(makeToolsCallRequest(bigA, QStringLiteral("hold"))));
        QVERIFY(peer.send(makeToolsCallRequest(bigB, QStringLiteral("hold"))));
        QVERIFY(spinUntil([&] {
            return heldCalls.size() == 4;
        }));

        // Reject duplicate integer id 1 while it runs.
        QVERIFY(peer.send(makeToolsCallRequest(qint64(1), QStringLiteral("hold"))));
        const QJsonObject dupErr = peer.readOne();
        QVERIFY(dupErr.contains(QLatin1StringView("error")));
        QCOMPARE(dupErr.value(QLatin1StringView("error")).toObject().value(QLatin1StringView("code")).toInt(),
                 ErrorCode::InvalidRequest);

        // Finish first two calls under server info v1.0, then update server info
        // to v2.0 and finish the remaining two calls to verify resultMeta() cache invalidation.
        QVERIFY(heldCalls[0].finish(McpResult::text(QStringLiteral("int-1"))));
        QVERIFY(heldCalls[1].finish(McpResult::text(QStringLiteral("str-1"))));
        const QList<QJsonObject> firstReplies = peer.read(2);
        QCOMPARE(firstReplies.size(), 2);
        for (const QJsonObject& reply : firstReplies) {
            const QJsonObject srvInfo = reply.value(QLatin1StringView("result"))
                                            .toObject()
                                            .value(QLatin1StringView("_meta"))
                                            .toObject()
                                            .value(MetaServerInfo)
                                            .toObject();
            QCOMPARE(srvInfo.value(QLatin1StringView("name")).toString(), QStringLiteral("dod-srv"));
            QCOMPARE(srvInfo.value(QLatin1StringView("version")).toString(), QStringLiteral("1.0"));
        }

        server.setServerInfo(QStringLiteral("dod-srv-v2"), QStringLiteral("2.0"));
        QVERIFY(heldCalls[2].finish(McpResult::text(QStringLiteral("big-a"))));
        QVERIFY(heldCalls[3].finish(McpResult::text(QStringLiteral("big-b"))));
        const QList<QJsonObject> secondReplies = peer.read(2);
        QCOMPARE(secondReplies.size(), 2);
        for (const QJsonObject& reply : secondReplies) {
            const QJsonObject srvInfo = reply.value(QLatin1StringView("result"))
                                            .toObject()
                                            .value(QLatin1StringView("_meta"))
                                            .toObject()
                                            .value(MetaServerInfo)
                                            .toObject();
            QCOMPARE(srvInfo.value(QLatin1StringView("name")).toString(), QStringLiteral("dod-srv-v2"));
            QCOMPARE(srvInfo.value(QLatin1StringView("version")).toString(), QStringLiteral("2.0"));
        }

        // Verify hasNonFinite() still catches NaN and logs the warning path.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("not finite")));
        QVERIFY(peer.send(makeToolsCallRequest(qint64(99), QStringLiteral("nf"))));
        const QJsonObject nfReply = peer.readOne();
        QVERIFY(nfReply.contains(QLatin1StringView("result")));
        QCOMPARE(nfReply.value(QLatin1StringView("id")).toInteger(), qint64(99));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorMcpDoD)

#include "test_phosphor_mcp_dod.moc"
