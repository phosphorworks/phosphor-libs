// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalSocket>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QVariant>
#include <QVariantList>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

using namespace PhosphorIpc;
using PhosphorIpcTests::RouterFixture;

// ---------------------------------------------------------------------------
// Cross-DSO allocation counting (operator new/new[] + C malloc/calloc/realloc)
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHOR_IPC_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHOR_IPC_HAS_SANITIZER 1
#else
#define PHOSPHOR_IPC_HAS_SANITIZER 0
#endif
#else
#define PHOSPHOR_IPC_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHOR_IPC_HAS_SANITIZER
#include <dlfcn.h>

namespace {

thread_local bool t_countAllocs = false;
thread_local std::uint64_t t_newCount = 0;
thread_local std::uint64_t t_mallocCount = 0;

struct ScopedAllocCounter
{
    ScopedAllocCounter()
    {
        t_newCount = 0;
        t_mallocCount = 0;
        t_countAllocs = true;
    }
    ~ScopedAllocCounter()
    {
        t_countAllocs = false;
    }
    void stop()
    {
        t_countAllocs = false;
    }
    std::uint64_t newAllocs() const
    {
        return t_newCount;
    }
    std::uint64_t mallocAllocs() const
    {
        return t_mallocCount;
    }
    std::uint64_t totalAllocs() const
    {
        return t_newCount + t_mallocCount;
    }
};

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using FreeFn = void (*)(void*);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
FreeFn g_realFree = nullptr;
std::atomic<int> g_initState{0}; // 0=uninit, 1=resolving, 2=ready
thread_local bool t_resolving = false;

alignas(std::max_align_t) unsigned char g_bootstrapBuf[65536];
std::atomic<std::size_t> g_bootstrapOff{0};

void* bootstrapAllocAligned(std::size_t bytes, std::size_t alignment) noexcept
{
    if (bytes == 0) {
        bytes = 1;
    }
    if (alignment < alignof(std::max_align_t)) {
        alignment = alignof(std::max_align_t);
    }
    if (bytes > sizeof(g_bootstrapBuf)) {
        return nullptr;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    std::size_t off = g_bootstrapOff.load(std::memory_order_relaxed);
    for (;;) {
        const std::size_t rem = static_cast<std::size_t>((base + off) % alignment);
        const std::size_t pad = rem == 0 ? 0 : (alignment - rem);
        if (pad > sizeof(g_bootstrapBuf) - off) {
            return nullptr;
        }
        const std::size_t alignedOff = off + pad;
        if (alignedOff > sizeof(g_bootstrapBuf) - bytes) {
            return nullptr;
        }
        if (g_bootstrapOff.compare_exchange_weak(off, alignedOff + bytes, std::memory_order_relaxed)) {
            return g_bootstrapBuf + alignedOff;
        }
    }
}

void* bootstrapAlloc(std::size_t bytes) noexcept
{
    return bootstrapAllocAligned(bytes, alignof(std::max_align_t));
}

bool isBootstrapPtr(const void* ptr) noexcept
{
    const auto p = reinterpret_cast<std::uintptr_t>(ptr);
    const auto lo = reinterpret_cast<std::uintptr_t>(g_bootstrapBuf);
    return p >= lo && p < lo + sizeof(g_bootstrapBuf);
}

void ensureRealAllocators() noexcept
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
        t_resolving = false;
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realFree) {
            std::abort();
        }
        g_initState.store(2, std::memory_order_release);
    } else {
        while (g_initState.load(std::memory_order_acquire) != 2) { }
    }
}

__attribute__((constructor(101))) void preResolveAllocators() noexcept
{
    ensureRealAllocators();
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) void* malloc(std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
    }
    return g_realMalloc(size);
}

__attribute__((visibility("default"))) void* calloc(std::size_t nmemb, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            if (nmemb != 0 && size > sizeof(g_bootstrapBuf) / nmemb) {
                return nullptr;
            }
            const std::size_t total = nmemb * size;
            void* p = bootstrapAlloc(total);
            if (p) {
                std::memset(p, 0, total);
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_mallocCount;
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
            void* fresh = bootstrapAlloc(size);
            if (fresh && ptr && isBootstrapPtr(ptr)) {
                const auto avail = static_cast<std::size_t>(static_cast<const unsigned char*>(fresh)
                                                            - static_cast<const unsigned char*>(ptr));
                std::memmove(fresh, ptr, size < avail ? size : avail);
            }
            return fresh;
        }
        ensureRealAllocators();
    }
    if (isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (t_countAllocs) {
            ++t_mallocCount;
        }
        void* fresh = g_realMalloc(size);
        if (fresh) {
            const auto avail = static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf))
                                                        - static_cast<const unsigned char*>(ptr));
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_countAllocs && size > 0) {
        ++t_mallocCount;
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
        ensureRealAllocators();
    }
    g_realFree(ptr);
}

} // extern "C"

__attribute__((visibility("default"))) void* operator new(std::size_t size)
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAlloc(size);
            if (!p) {
                std::abort();
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = g_realMalloc(size == 0 ? 1 : size);
    if (!p) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    return g_realMalloc(size == 0 ? 1 : size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    const std::size_t alignment = static_cast<std::size_t>(align);
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, alignment);
            if (!p) {
                std::abort();
            }
            return p;
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    const std::size_t allocAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    if (posix_memalign(&p, allocAlign, size == 0 ? 1 : size) != 0) {
        std::abort();
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    const std::size_t alignment = static_cast<std::size_t>(align);
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_countAllocs) {
        ++t_newCount;
    }
    void* p = nullptr;
    const std::size_t allocAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    if (posix_memalign(&p, allocAlign, size == 0 ? 1 : size) != 0) {
        return nullptr;
    }
    return p;
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, nt);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, align, nt);
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    if (!ptr || isBootstrapPtr(ptr)) {
        return;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return;
        }
        ensureRealAllocators();
    }
    g_realFree(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    ::operator delete(ptr);
}

#endif // !defined(Q_MOC_RUN) && !PHOSPHOR_IPC_HAS_SANITIZER

namespace {

class DodTarget : public QObject
{
    Q_OBJECT
public:
    explicit DodTarget(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    Q_INVOKABLE int add(int a, int b) const
    {
        return a + b;
    }
    Q_INVOKABLE int add(int a, int b, int c) const
    {
        return a + b + c;
    }
    Q_INVOKABLE int strLen(const QString& s) const
    {
        return static_cast<int>(s.size());
    }

Q_SIGNALS:
    void pinged(int value);
    void secondary();
};

class AltTarget : public QObject
{
    Q_OBJECT
public:
    explicit AltTarget(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    Q_INVOKABLE int add(int a, int b) const
    {
        return (a + b) * 10;
    }
};

} // namespace

class TestPhosphorIpcDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void routerCachedMethodTableAndTargetReplacement()
    {
        IpcRouter router;
        auto first = std::make_unique<DodTarget>();
        QVERIFY(router.registerTarget(QStringLiteral("t"), first.get()));

        IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::InvokeFailed;
        QCOMPARE(router.invoke(QStringLiteral("t"), QStringLiteral("add"), {3, 4}, &outcome).toInt(), 7);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::Ok);
        QCOMPARE(router.invoke(QStringLiteral("t"), QStringLiteral("add"), {3, 4, 5}, &outcome).toInt(), 12);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::Ok);

        // Wrong arity hits the name-only fallback and reports ArgCountMismatch.
        router.invoke(QStringLiteral("t"), QStringLiteral("add"), {3}, &outcome);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::ArgCountMismatch);

        // Replacing the target under the same name rebuilds the cached method table.
        router.unregisterTarget(QStringLiteral("t"), first.get());
        AltTarget second;
        QVERIFY(router.registerTarget(QStringLiteral("t"), &second));
        QCOMPARE(router.invoke(QStringLiteral("t"), QStringLiteral("add"), {3, 4}, &outcome).toInt(), 70);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::Ok);
    }

    void routerBroadcastSpillsPast16SubscribersAndSwapAndPopUnsub()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        DodTarget target;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("dod"), &target));
        QVERIFY(fixture.router.start(fixture.sockPath));

        // 20 subscribers exceed the 16-entry stack buffer in broadcastEvent().
        constexpr int SubCount = 20;
        std::vector<std::unique_ptr<QLocalSocket>> clients;
        clients.reserve(SubCount);
        for (int i = 0; i < SubCount; ++i) {
            auto sock = std::make_unique<QLocalSocket>();
            sock->connectToServer(fixture.sockPath);
            QVERIFY(sock->waitForConnected(2000));
            const qint64 subId = 100 + i;
            sock->write(writeLine(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("subscribe")},
                {QStringLiteral("id"), subId},
                {QStringLiteral("target"), QStringLiteral("dod")},
                {QStringLiteral("signal"), QStringLiteral("pinged")},
            }));
            // Add a second subscription on client 0 so handleUnsubscribe() exercises swap-and-pop.
            if (i == 0) {
                sock->write(writeLine(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("subscribe")},
                    {QStringLiteral("id"), qint64(999)},
                    {QStringLiteral("target"), QStringLiteral("dod")},
                    {QStringLiteral("signal"), QStringLiteral("secondary")},
                }));
            }
            sock->flush();
            clients.push_back(std::move(sock));
        }

        // Drain subscribe replies.
        for (int i = 0; i < SubCount; ++i) {
            const int expectedReplies = (i == 0) ? 2 : 1;
            int gotReplies = 0;
            QTRY_VERIFY_WITH_TIMEOUT(
                [&]() {
                    while (clients[static_cast<std::size_t>(i)]->canReadLine()) {
                        clients[static_cast<std::size_t>(i)]->readLine();
                        ++gotReplies;
                    }
                    return gotReplies == expectedReplies;
                }(),
                2000);
        }

        fixture.router.broadcastEvent(QStringLiteral("dod"), QStringLiteral("pinged"), QJsonArray{42});
        for (int i = 0; i < SubCount; ++i) {
            auto& sock = clients[static_cast<std::size_t>(i)];
            QTRY_VERIFY_WITH_TIMEOUT(sock->canReadLine(), 2000);
            const QByteArray line = sock->readLine();
            const QJsonObject obj = QJsonDocument::fromJson(line).object();
            QCOMPARE(obj.value(QLatin1String(Field::Type)).toString(), QStringLiteral("event"));
            QCOMPARE(obj.value(QLatin1String(Field::SubscriptionId)).toInteger(), qint64(100 + i));
            const QJsonArray evArgs = obj.value(QLatin1String(Field::Args)).toArray();
            QCOMPARE(evArgs.size(), 1);
            QCOMPARE(evArgs.at(0).toInt(), 42);
        }

        // Unsubscribe client 0's first subscription (index 0 of 2) to exercise swap-and-pop.
        clients[0]->write(writeLine(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("unsubscribe")},
            {QStringLiteral("id"), qint64(500)},
            {QStringLiteral("subscriptionId"), qint64(100)},
        }));
        clients[0]->flush();
        QTRY_VERIFY_WITH_TIMEOUT(clients[0]->canReadLine(), 2000);
        const QJsonObject unsubReply = QJsonDocument::fromJson(clients[0]->readLine()).object();
        QCOMPARE(unsubReply.value(QLatin1String(Field::Type)).toString(), QStringLiteral("reply"));

        // Unregister target so endSubscriptionsTo() exercises backward swap-and-pop.
        fixture.router.unregisterTarget(QStringLiteral("dod"), &target);
        QTRY_VERIFY_WITH_TIMEOUT(clients[0]->canReadLine(), 2000);
        const QJsonObject endErr = QJsonDocument::fromJson(clients[0]->readLine()).object();
        QCOMPARE(endErr.value(QLatin1String(Field::Type)).toString(), QStringLiteral("error"));
        QCOMPARE(endErr.value(QLatin1String(Field::Id)).toInteger(), qint64(999));

        fixture.router.stop();
    }

    void clientOutboundValidationIgnoresBracketsInsideStrings()
    {
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        DodTarget target;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("dod"), &target));
        QVERIFY(fixture.router.start(fixture.sockPath));

        IpcClient client;
        QSignalSpy connected(&client, &IpcClient::connected);
        QVERIFY(client.connectToServer(fixture.sockPath));
        QTRY_VERIFY_WITH_TIMEOUT(!connected.isEmpty(), 2000);

        // String containing > 1024 '[' characters and escaped quotes must NOT
        // trip the JSON nesting depth check.
        const QString bracketsAndQuotes = QString(1200, QLatin1Char('[')) + QStringLiteral("\\\"{{{{");
        IpcReply lenReply;
        bool gotLenReply = false;
        client.call(QStringLiteral("dod"), QStringLiteral("strLen"), QJsonArray{bracketsAndQuotes},
                    [&](const IpcReply& reply) {
                        lenReply = reply;
                        gotLenReply = true;
                    });
        QTRY_VERIFY_WITH_TIMEOUT(gotLenReply, 2000);
        QVERIFY(!lenReply.isError());
        QCOMPARE(lenReply.result.toInt(), static_cast<int>(bracketsAndQuotes.size()));

        // Out-of-range subscriptionId (> 2^53) must fail client-side as InvalidRequest.
        IpcReply outOfRangeReply;
        bool gotOutOfRange = false;
        client.unsubscribe((qint64(1) << 53) + 1, [&](const IpcReply& reply) {
            outOfRangeReply = reply;
            gotOutOfRange = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(gotOutOfRange, 2000);
        QCOMPARE(outOfRangeReply.errorCode, QString::fromLatin1(ClientErrorCode::InvalidRequest));
        QVERIFY(outOfRangeReply.fromClient);

        client.close();
        fixture.router.stop();
    }

    void hotPathsZeroHeapAllocations()
    {
#if PHOSPHOR_IPC_HAS_SANITIZER
        QSKIP("Allocator interposition is disabled under sanitizers");
#else
        // Dual genuine cross-DSO positive controls verifying both C++ operator
        // new and C/Qt malloc inside libPhosphorIpcCore.so are intercepted.
        {
            ScopedAllocCounter probeNew;
            IpcClient probeClient;
            probeNew.stop();
            QVERIFY2(probeNew.newAllocs() > 0, "Expected cross-DSO operator new inside libPhosphorIpcCore.so");
            QCOMPARE(probeClient.state(), IpcClient::State::Unconnected);
        }
        {
            const QJsonObject reply = buildReply(1, QStringLiteral("ok"));
            ScopedAllocCounter probeMalloc;
            const QByteArray bytes = writeLine(reply);
            probeMalloc.stop();
            QVERIFY2(probeMalloc.mallocAllocs() > 0, "Expected cross-DSO malloc inside libPhosphorIpcCore.so");
            QVERIFY(!bytes.isEmpty());
        }

        IpcRouter router;
        DodTarget target;
        QVERIFY(router.registerTarget(QStringLiteral("dod"), &target));

        const QString targetName = QStringLiteral("dod");
        const QString fnName = QStringLiteral("add");
        const QString sigName = QStringLiteral("pinged");
        const QVariantList args = {QVariant(17), QVariant(25)};

        // Warm one call so QMetaType / Qt caches are initialized.
        IpcRouter::InvokeOutcome warmOutcome = IpcRouter::InvokeOutcome::InvokeFailed;
        QCOMPARE(router.invoke(targetName, fnName, args, &warmOutcome).toInt(), 42);
        QCOMPARE(warmOutcome, IpcRouter::InvokeOutcome::Ok);

        // Steady-state IpcRouter::invoke(), target(), and hasSubscribers() perform
        // zero heap allocations.
        {
            qint64 sink = 0;
            ScopedAllocCounter counter;
            for (int i = 0; i < 64; ++i) {
                IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::InvokeFailed;
                sink += router.invoke(targetName, fnName, args, &outcome).toInt();
                sink += (router.target(targetName) != nullptr) ? 1 : 0;
                sink += router.hasSubscribers(targetName, sigName) ? 1 : 0;
            }
            counter.stop();
            QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
            QCOMPARE(sink, qint64(64) * (42 + 1 + 0));
        }
#endif
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcDoD)
#include "test_phosphor_ipc_dod.moc"
