// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/Client.h>
#include <PhosphorDBus/ObjectManager.h>
#include <PhosphorDBus/SingleInstanceService.h>

#include <QByteArray>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_LEAK__)                        \
    || defined(__SANITIZE_UNDEFINED__)
#define PHOSPHORDBUS_DOD_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define PHOSPHORDBUS_DOD_HAS_SANITIZER 1
#else
#define PHOSPHORDBUS_DOD_HAS_SANITIZER 0
#endif
#else
#define PHOSPHORDBUS_DOD_HAS_SANITIZER 0
#endif

#if !defined(Q_MOC_RUN) && !PHOSPHORDBUS_DOD_HAS_SANITIZER
#include <dlfcn.h>

namespace {

// Thread-local counters keep background QtDBus and QTest watchdog threads out
// of AllocScope counts.
thread_local int t_allocDepth = 0;
thread_local std::uint64_t t_newCalls = 0;
thread_local std::uint64_t t_mallocCalls = 0;

struct AllocSnapshot
{
    std::uint64_t newCalls = 0;
    std::uint64_t mallocCalls = 0;

    [[nodiscard]] std::uint64_t totalAllocs() const noexcept
    {
        return newCalls + mallocCalls;
    }
};

struct AllocScope
{
    AllocScope() noexcept
    {
        if (t_allocDepth == 0) {
            t_newCalls = 0;
            t_mallocCalls = 0;
        }
        ++t_allocDepth;
    }

    ~AllocScope() noexcept
    {
        --t_allocDepth;
    }

    AllocScope(const AllocScope&) = delete;
    AllocScope& operator=(const AllocScope&) = delete;

    [[nodiscard]] AllocSnapshot snapshot() const noexcept
    {
        return {t_newCalls, t_mallocCalls};
    }
};

using MallocFn = void* (*)(std::size_t);
using CallocFn = void* (*)(std::size_t, std::size_t);
using ReallocFn = void* (*)(void*, std::size_t);
using ReallocArrayFn = void* (*)(void*, std::size_t, std::size_t);
using PosixMemalignFn = int (*)(void**, std::size_t, std::size_t);
using AlignedAllocFn = void* (*)(std::size_t, std::size_t);
using MemalignFn = void* (*)(std::size_t, std::size_t);
using FreeFn = void (*)(void*);

MallocFn g_realMalloc = nullptr;
CallocFn g_realCalloc = nullptr;
ReallocFn g_realRealloc = nullptr;
ReallocArrayFn g_realReallocArray = nullptr;
PosixMemalignFn g_realPosixMemalign = nullptr;
AlignedAllocFn g_realAlignedAlloc = nullptr;
MemalignFn g_realMemalign = nullptr;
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
        const std::size_t pad = (rem == 0) ? 0 : (alignment - rem);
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
        g_realReallocArray = reinterpret_cast<ReallocArrayFn>(dlsym(RTLD_NEXT, "reallocarray"));
        g_realPosixMemalign = reinterpret_cast<PosixMemalignFn>(dlsym(RTLD_NEXT, "posix_memalign"));
        g_realAlignedAlloc = reinterpret_cast<AlignedAllocFn>(dlsym(RTLD_NEXT, "aligned_alloc"));
        g_realMemalign = reinterpret_cast<MemalignFn>(dlsym(RTLD_NEXT, "memalign"));
        g_realFree = reinterpret_cast<FreeFn>(dlsym(RTLD_NEXT, "free"));
        t_resolving = false;
        if (!g_realMalloc || !g_realCalloc || !g_realRealloc || !g_realPosixMemalign || !g_realFree) {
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

void* allocUnaligned(std::size_t size) noexcept
{
    if (size == 0) {
        size = 1;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAlloc(size);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_newCalls;
    }
    return g_realMalloc(size);
}

void* allocAligned(std::size_t size, std::align_val_t alignVal) noexcept
{
    if (size == 0) {
        size = 1;
    }
    const std::size_t alignment = std::max(static_cast<std::size_t>(alignVal), sizeof(void*));
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_newCalls;
    }
    void* ptr = nullptr;
    const int rc = g_realPosixMemalign(&ptr, alignment, size);
    return (rc == 0) ? ptr : nullptr;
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
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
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
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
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
    if (ptr && isBootstrapPtr(ptr)) {
        if (size == 0) {
            return nullptr;
        }
        if (t_allocDepth > 0) {
            ++t_mallocCalls;
        }
        void* fresh = g_realMalloc(size);
        if (fresh) {
            const auto avail = static_cast<std::size_t>((g_bootstrapBuf + sizeof(g_bootstrapBuf))
                                                        - static_cast<const unsigned char*>(ptr));
            std::memcpy(fresh, ptr, size < avail ? size : avail);
        }
        return fresh;
    }
    if (t_allocDepth > 0 && size > 0) {
        ++t_mallocCalls;
    }
    return g_realRealloc(ptr, size);
}

__attribute__((visibility("default"))) void* reallocarray(void* ptr, std::size_t nmemb, std::size_t size) noexcept
{
    if (nmemb != 0 && size > (~std::size_t{0}) / nmemb) {
        errno = ENOMEM;
        return nullptr;
    }
    const std::size_t total = nmemb * size;
    if (g_initState.load(std::memory_order_acquire) != 2 || (ptr && isBootstrapPtr(ptr)) || !g_realReallocArray) {
        return realloc(ptr, total);
    }
    if (t_allocDepth > 0 && total > 0) {
        ++t_mallocCalls;
    }
    return g_realReallocArray(ptr, nmemb, size);
}

__attribute__((visibility("default"))) int posix_memalign(void** memptr, std::size_t alignment,
                                                          std::size_t size) noexcept
{
    if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
        return EINVAL;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            void* p = bootstrapAllocAligned(size, alignment);
            if (!p) {
                return ENOMEM;
            }
            *memptr = p;
            return 0;
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
    }
    return g_realPosixMemalign(memptr, alignment, size);
}

__attribute__((visibility("default"))) void* aligned_alloc(std::size_t alignment, std::size_t size) noexcept
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        errno = EINVAL;
        return nullptr;
    }
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
    }
    if (g_realAlignedAlloc) {
        return g_realAlignedAlloc(alignment, size);
    }
    void* ptr = nullptr;
    const std::size_t a = std::max(alignment, sizeof(void*));
    return (g_realPosixMemalign(&ptr, a, size) == 0) ? ptr : nullptr;
}

__attribute__((visibility("default"))) void* memalign(std::size_t alignment, std::size_t size) noexcept
{
    if (g_initState.load(std::memory_order_acquire) != 2) {
        if (t_resolving) {
            return bootstrapAllocAligned(size, alignment);
        }
        ensureRealAllocators();
    }
    if (t_allocDepth > 0) {
        ++t_mallocCalls;
    }
    if (g_realMemalign) {
        return g_realMemalign(alignment, size);
    }
    void* ptr = nullptr;
    const std::size_t a = std::max(alignment, sizeof(void*));
    return (g_realPosixMemalign(&ptr, a, size) == 0) ? ptr : nullptr;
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
    void* ptr = allocUnaligned(size);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align)
{
    void* ptr = allocAligned(size, align);
    if (!ptr) {
        std::abort();
    }
    return ptr;
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return allocUnaligned(size);
}

__attribute__((visibility("default"))) void* operator new(std::size_t size, std::align_val_t align,
                                                          const std::nothrow_t&) noexcept
{
    return allocAligned(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align)
{
    return ::operator new(size, align);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, nt);
}

__attribute__((visibility("default"))) void* operator new[](std::size_t size, std::align_val_t align,
                                                            const std::nothrow_t& nt) noexcept
{
    return ::operator new(size, align, nt);
}

__attribute__((visibility("default"))) void operator delete(void* ptr) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free(ptr);
}

__attribute__((visibility("default"))) void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    free(ptr);
}
#endif // !defined(Q_MOC_RUN) && !PHOSPHORDBUS_DOD_HAS_SANITIZER

using namespace PhosphorDBus;

using ManagedObjectMap = QMap<QDBusObjectPath, InterfaceMap>;
Q_DECLARE_METATYPE(InterfaceMap)
Q_DECLARE_METATYPE(ManagedObjectMap)

namespace {

constexpr auto kDodService = "org.phosphor_works.Dod.ObjectManager";

class DodObjectManagerServer : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.DBus.ObjectManager")

public:
    explicit DodObjectManagerServer(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    ManagedObjectMap objects;

    void emitInterfacesRemoved(const QString& path, const QStringList& interfaces)
    {
        Q_EMIT InterfacesRemoved(QDBusObjectPath(path), interfaces);
    }

public Q_SLOTS:
    ManagedObjectMap GetManagedObjects() const
    {
        return objects;
    }

Q_SIGNALS:
    void InterfacesAdded(const QDBusObjectPath& path, InterfaceMap interfaces);
    void InterfacesRemoved(const QDBusObjectPath& path, QStringList interfaces);
};

} // namespace

class PhosphorDBusDodTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        qDBusRegisterMetaType<InterfaceMap>();
        qDBusRegisterMetaType<ManagedObjectMap>();
    }

    void singleInstanceIdsEdgeCases()
    {
        const SingleInstanceIds empty = SingleInstanceIds::forAppId(QString());
        QCOMPARE(empty.serviceName, QString());
        QCOMPARE(empty.objectPath, QStringLiteral("/"));
        QCOMPARE(empty.interfaceName, QString());

        const SingleInstanceIds plain = SingleInstanceIds::forAppId(QStringLiteral("SimpleApp"));
        QCOMPARE(plain.objectPath, QStringLiteral("/SimpleApp"));

        const SingleInstanceIds dotted = SingleInstanceIds::forAppId(QStringLiteral("org.example.my-cool-app.v2"));
        QCOMPARE(dotted.serviceName, QStringLiteral("org.example.my-cool-app.v2"));
        QCOMPARE(dotted.objectPath, QStringLiteral("/org/example/my_cool_app/v2"));
        QCOMPARE(dotted.interfaceName, QStringLiteral("org.example.my-cool-app.v2"));
    }

    void clientCreateCallEmptyAndNonEmptyArgs()
    {
        const Client client(QDBusConnection::sessionBus(), QStringLiteral("org.example.Svc"), QStringLiteral("/obj"));

        const QDBusMessage emptyMsg = client.createCall(QStringLiteral("org.example.Iface"), QStringLiteral("Ping"));
        QCOMPARE(emptyMsg.type(), QDBusMessage::MethodCallMessage);
        QVERIFY(emptyMsg.arguments().isEmpty());

        const QDBusMessage argMsg =
            client.createCall(QStringLiteral("org.example.Iface"), QStringLiteral("Set"), {7, QStringLiteral("v")});
        QCOMPARE(argMsg.arguments().size(), 2);
        QCOMPARE(argMsg.arguments().at(0).toInt(), 7);
        QCOMPARE(argMsg.arguments().at(1).toString(), QStringLiteral("v"));
    }

    void objectManagerSafeSelfDestructionDuringInitialWalk()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            QSKIP("no session bus available");
        }
        if (!bus.registerService(QLatin1String(kDodService))) {
            QSKIP("could not own the DoD test service name");
        }
        const auto unregService = qScopeGuard([&bus]() {
            bus.unregisterService(QLatin1String(kDodService));
        });

        DodObjectManagerServer server;
        for (int i = 0; i < 4; ++i) {
            InterfaceMap ifaces;
            ifaces.insert(QStringLiteral("org.example.Node1"), QVariantMap{{QStringLiteral("Index"), i}});
            server.objects.insert(QDBusObjectPath(QStringLiteral("/org/example/node_%1").arg(i)), ifaces);
        }
        QVERIFY(bus.registerObject(QStringLiteral("/"), &server,
                                   QDBusConnection::ExportAdaptors | QDBusConnection::ExportAllContents));
        const auto unregObj = qScopeGuard([&bus]() {
            bus.unregisterObject(QStringLiteral("/"));
        });

        // Destroy the ObjectManager inside the first interfacesAdded callback.
        // Batch-demarshal plus QPointer guards must stop further emissions and
        // skip setting ready without dereferencing freed Private state.
        auto om = std::make_unique<ObjectManager>(bus, QLatin1String(kDodService), QStringLiteral("/"));
        int addedCount = 0;
        int readyCount = 0;
        QObject::connect(om.get(), &ObjectManager::interfacesAdded, this, [&om, &addedCount](const QString&) {
            ++addedCount;
            om.reset();
        });
        QObject::connect(om.get(), &ObjectManager::ready, this, [&readyCount]() {
            ++readyCount;
        });

        QTRY_COMPARE(addedCount, 1);
        QCOMPARE(om.get(), nullptr);
        QCOMPARE(readyCount, 0);

        // Also verify empty InterfacesRemoved is dropped and non-empty delivers.
        ObjectManager om2(bus, QLatin1String(kDodService), QStringLiteral("/"));
        QSignalSpy readySpy(&om2, &ObjectManager::ready);
        QSignalSpy removedSpy(&om2, &ObjectManager::interfacesRemoved);
        QVERIFY(readySpy.wait(3000));

        server.emitInterfacesRemoved(QStringLiteral("/org/example/node_0"), {});
        server.emitInterfacesRemoved(QStringLiteral("/org/example/node_1"), {QStringLiteral("org.example.Node1")});
        QVERIFY(removedSpy.wait(3000));
        QCOMPARE(removedSpy.count(), 1);
        QCOMPARE(removedSpy.at(0).at(0).toString(), QStringLiteral("/org/example/node_1"));
        QCOMPARE(removedSpy.at(0).at(1).toStringList(), QStringList{QStringLiteral("org.example.Node1")});
    }

    void allocationBoundsAndZeroAllocQueries()
    {
#if PHOSPHORDBUS_DOD_HAS_SANITIZER
        QSKIP("Custom allocator interposition is disabled under sanitizers");
#else
        // Positive cross-DSO probes verify allocator interposition.
        // QObject allocates QObjectPrivate via operator new inside libQt6Core.so.
        // QByteArray::reserve allocates via malloc inside libQt6Core.so.
        {
            AllocSnapshot snap;
            {
                AllocScope probe;
                QObject obj;
                QByteArray bytes;
                bytes.reserve(256);
                bytes.append('x');
                snap = probe.snapshot();
            }
            QVERIFY2(snap.newCalls > 0, "Cross-DSO operator new interposition did not trigger");
            QVERIFY2(snap.mallocCalls > 0, "Cross-DSO malloc interposition did not trigger");
        }

        // 1. SingleInstanceIds::forAppId performs 1 heap allocation per call
        //    for the pre-sized objectPath QString. Both serviceName and
        //    interfaceName share the buffer of appId.
        {
            const QString appId = QStringLiteral("org.phosphor_works.my-sample-app.v2");
            constexpr int iterations = 1000;
            qsizetype totalLen = 0;
            AllocSnapshot snap;
            {
                AllocScope scope;
                for (int i = 0; i < iterations; ++i) {
                    const SingleInstanceIds ids = SingleInstanceIds::forAppId(appId);
                    totalLen += ids.objectPath.size();
                }
                snap = scope.snapshot();
            }
            QCOMPARE(totalLen, static_cast<qsizetype>(iterations) * (appId.size() + 1));
            QCOMPARE(snap.totalAllocs(), static_cast<std::uint64_t>(iterations));
        }

        // 2. Value accessors on Client, SingleInstanceService, and ObjectManager
        //    allocate 0 times in steady state.
        {
            QDBusConnection disconnected = QDBusConnection::connectToBus(
                QStringLiteral("unix:path=/phosphor-nonexistent-dod-bus"), QStringLiteral("phosphor-dbus-dod-inert"));
            const auto disconnectBus = qScopeGuard([]() {
                QDBusConnection::disconnectFromBus(QStringLiteral("phosphor-dbus-dod-inert"));
            });
            const Client client(disconnected, QStringLiteral("org.example.Svc"), QStringLiteral("/example/Obj"));
            QObject exported;
            const SingleInstanceService sis(SingleInstanceIds::forAppId(QStringLiteral("org.example.App")), &exported,
                                            disconnected);
            const ObjectManager om(disconnected, QStringLiteral("org.example.Svc"), QStringLiteral("/"));

            qsizetype checksum = 0;
            AllocSnapshot snap;
            {
                AllocScope scope;
                for (int i = 0; i < 5000; ++i) {
                    checksum += client.service().size();
                    checksum += client.objectPath().size();
                    checksum += sis.ids().objectPath.size();
                    checksum += sis.isClaimed() ? 1 : 0;
                    checksum += om.service().size();
                    checksum += om.rootPath().size();
                    checksum += om.isReady() ? 1 : 0;
                }
                snap = scope.snapshot();
            }
            QVERIFY(checksum > 0);
            QCOMPARE(snap.totalAllocs(), std::uint64_t{0});
        }
#endif
    }
};

QTEST_GUILESS_MAIN(PhosphorDBusDodTest)
#include "test_phosphordbus_dod.moc"
