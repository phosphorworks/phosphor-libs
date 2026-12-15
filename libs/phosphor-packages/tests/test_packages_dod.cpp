// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/AppProfile.h>
#include <PhosphorPackages/PackageIndex.h>
#include <PhosphorPackages/TreeHash.h>
#include <PhosphorPackages/Version.h>

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

#if !defined(Q_MOC_RUN)
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)             \
    || __has_feature(leak_sanitizer)
#define PHOSPHORPACKAGES_DOD_SANITIZER_ACTIVE 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PHOSPHORPACKAGES_DOD_SANITIZER_ACTIVE 1
#endif
#endif

#if !defined(Q_MOC_RUN) && !defined(PHOSPHORPACKAGES_DOD_SANITIZER_ACTIVE) && (defined(__linux__) || defined(__GLIBC__))
#define PHOSPHORPACKAGES_DOD_ALLOC_INTERPOSE 1
#include <dlfcn.h>
#endif

#if defined(PHOSPHORPACKAGES_DOD_ALLOC_INTERPOSE)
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

using namespace PhosphorPackages;

class TestPhosphorPackagesDoD : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void treeUtf8OrderingAndLongNonAsciiPaths()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // U+E000 sorts before U+10000 in UTF-8 (0xEE < 0xF0), opposite to
        // UTF-16 code unit order (0xE000 > 0xD800).
        const QString puaName = QString(QChar(0xE000)) + QStringLiteral(".txt");
        const QString suppName = QString::fromUtf8("\xF0\x90\x80\x80.txt");
        const QString subDir = QString(80, QLatin1Char('b'));
        // 80 + 1 + 175 = exact 256-byte stack boundary.
        const QString exact256Name = QString(171, QLatin1Char('c')) + QStringLiteral(".txt");
        // 80 + 1 + 204 = 285 bytes (> 256-byte ASCII spill).
        const QString longName = QString(200, QLatin1Char('a')) + QStringLiteral(".txt");
        QVERIFY(QDir(dir.path()).mkpath(subDir));

        const QStringList relPaths = {
            puaName,
            suppName,
            subDir + QLatin1Char('/') + exact256Name,
            subDir + QLatin1Char('/') + longName,
        };
        QCOMPARE(relPaths.at(2).size(), 256);
        QVERIFY(relPaths.at(3).size() > 256);
        for (const QString& rel : relPaths) {
            QFile f(QDir(dir.path()).filePath(rel));
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(rel.toUtf8()), rel.toUtf8().size());
        }

        Tree tree;
        const Limits limits;
        QCOMPARE(Tree::compute(dir.path(), limits, tree), QString());
        QCOMPARE(tree.files.size(), 4);
        // Verify strict UTF-8 byte ordering across all entries.
        for (qsizetype i = 1; i < tree.files.size(); ++i) {
            QVERIFY(tree.files.at(i - 1).path.toUtf8() < tree.files.at(i).path.toUtf8());
        }
        // Verify binary search finds every path including supplementary, 256-byte, and >256-byte paths.
        for (const QString& rel : relPaths) {
            const TreeFile* found = tree.find(rel);
            QVERIFY(found != nullptr);
            QCOMPARE(found->path, rel);
        }
        // Verify unpaired UTF-16 surrogate fallback in Tree::find().
        const QString loneSurrogatePath = QString(QChar(0xD800)) + QStringLiteral(".txt");
        QCOMPARE(tree.find(loneSurrogatePath), nullptr);

        // Compute canonical reference SHA-256 directly to verify stack and spill branches of Tree::hashOf().
        QCryptographicHash refHash(QCryptographicHash::Sha256);
        for (const TreeFile& tf : tree.files) {
            const QByteArray line =
                tf.sha256.toHex() + ' ' + QByteArray::number(tf.size) + ' ' + tf.path.toUtf8() + '\n';
            refHash.addData(line);
        }
        const QString expectedHash = QStringLiteral("sha256-") + QString::fromLatin1(refHash.result().toHex());
        QCOMPARE(tree.hash, expectedHash);
    }

    void packageIndexSearchWordMatchingAndZeroAllocHotPaths()
    {
        AppProfile profile;
        profile.apiVersion = 1;
        profile.codeSuffixes = {QStringLiteral(".luau")};
        profile.permissionNames = {QStringLiteral("clipboard")};

        // Verify PackageIndex::search matches across id, name, and description
        // with more than 8 words (spilling QVarLengthArray<QStringView, 8>).
        PackageIndex idx;
        IndexEntry entry;
        entry.id = QStringLiteral("alpha_pkg");
        entry.name = QStringLiteral("Bravo Charlie Delta");
        entry.description = QStringLiteral("Echo Foxtrot Golf Hotel India Juliet");
        idx.packages.insert(entry.id, entry);

        const QList<IndexEntry> matched =
            idx.search(QStringLiteral("  ALPHA bravo charlie delta echo foxtrot golf hotel india juliet "));
        QCOMPARE(matched.size(), 1);
        QCOMPARE(matched.at(0).id, QStringLiteral("alpha_pkg"));
        QVERIFY(idx.search(QStringLiteral("alpha nonexistent")).isEmpty());

        // Verify PE detection and case-insensitive suffix rejection.
        QByteArray fakePe(0x80, '\0');
        fakePe[0] = 'M';
        fakePe[1] = 'Z';
        fakePe[0x3c] = 0x40;
        fakePe[0x40] = 'P';
        fakePe[0x41] = 'E';
        QVERIFY(!profile.checkFile(QStringLiteral("data.txt"), fakePe, false).isEmpty());
        QVERIFY(!profile.checkFile(QStringLiteral("script.PY"), QByteArray("print(1)\n"), false).isEmpty());
        QVERIFY(profile.checkFile(QStringLiteral("main.LUAU"), QByteArray("return 1\n"), false).isEmpty());

#if defined(PHOSPHORPACKAGES_DOD_ALLOC_INTERPOSE)
        // Positive control 1: verify C++ operator new inside libPhosphorPackages.so
        // routes through our interposer (Tree::hashOf allocates QCryptographicHashPrivate).
        {
            const QList<TreeFile> probeFiles = {
                TreeFile{QStringLiteral("a.txt"), 1, QCryptographicHash::hash("a", QCryptographicHash::Sha256)},
            };
            ScopedAllocCounter probeNew;
            const QString h = Tree::hashOf(probeFiles);
            QVERIFY(probeNew.newAllocs() > 0);
            QVERIFY(isTreeHash(h));
        }
        // Positive control 2: verify C malloc inside libPhosphorPackages.so
        // routes through our interposer (Version::toString allocates QString storage).
        {
            const Version v{12, 34, 56};
            ScopedAllocCounter probeMalloc;
            const QString text = v.toString();
            QVERIFY(probeMalloc.mallocAllocs() > 0);
            QCOMPARE(text, QStringLiteral("12.34.56"));
        }

        // Steady-state hot paths must perform zero heap allocations.
        const QString verStr = QStringLiteral("12.345.678");
        const QString tagStr = QStringLiteral("v12.345.678");
        const QString pkgId = QStringLiteral("valid_pkg-1");
        const QString idxName = QStringLiteral("valid-index-1");
        const QString hashStr = QStringLiteral("sha256-") + QString(64, QLatin1Char('a'));
        const QString relPath = QStringLiteral("src/init.luau");
        const QByteArray textData("return { ok = true }\n");

        Tree tree;
        for (int i = 0; i < 16; ++i) {
            const QString p = QStringLiteral("file_%1.luau").arg(i, 2, 10, QLatin1Char('0'));
            tree.files.append(TreeFile{p, 10, QByteArray(32, '\x01')});
        }
        const QString lookupPath = QStringLiteral("file_09.luau");

        ScopedAllocCounter counter;
        int sink = 0;
        for (int i = 0; i < 64; ++i) {
            sink += Version::parse(verStr).has_value() ? 1 : 0;
            sink += Version::fromTag(tagStr).has_value() ? 1 : 0;
            sink += isPackageId(pkgId) ? 1 : 0;
            sink += isIndexName(idxName) ? 1 : 0;
            sink += isTreeHash(hashStr) ? 1 : 0;
            sink += profile.checkFile(relPath, textData, false).isEmpty() ? 1 : 0;
            sink += tree.find(lookupPath) != nullptr ? 1 : 0;
        }
        QCOMPARE(counter.totalAllocs(), std::uint64_t(0));
        QCOMPARE(sink, 64 * 7);
#endif
    }
};

QTEST_GUILESS_MAIN(TestPhosphorPackagesDoD)

#include "test_packages_dod.moc"
