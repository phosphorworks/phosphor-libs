// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/TreeHash.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QLatin1StringView>
#include <QStringView>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>

#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace PhosphorPackages {

namespace {
constexpr int MaxDepth = 16;

/// Decodes the next Unicode scalar value from @p s at @p pos. Sets @p lone to
/// true when an unpaired UTF-16 surrogate appears.
char32_t nextScalar(QStringView s, qsizetype& pos, bool& lone) noexcept
{
    const char16_t u = s.at(pos++).unicode();
    if (u < 0xD800 || u > 0xDFFF)
        return u;
    if (u <= 0xDBFF && pos < s.size()) {
        const char16_t low = s.at(pos).unicode();
        if (low >= 0xDC00 && low <= 0xDFFF) {
            ++pos;
            return 0x10000 + ((char32_t(u - 0xD800) << 10) | char32_t(low - 0xDC00));
        }
    }
    lone = true;
    return 0xFFFD;
}

/// Compares @p a and @p b in UTF-8 byte order without allocating for valid
/// UTF-16 strings. Falls back to QString::toUtf8() on unpaired surrogates.
bool utf8Less(const QString& a, const QString& b)
{
    const QStringView av(a);
    const QStringView bv(b);
    const qsizetype an = av.size();
    const qsizetype bn = bv.size();
    qsizetype ia = 0;
    qsizetype ib = 0;
    while (ia < an && ib < bn) {
        const char16_t ua = av.at(ia).unicode();
        const char16_t ub = bv.at(ib).unicode();
        if (ua == ub && (ua < 0xD800 || ua > 0xDFFF)) {
            ++ia;
            ++ib;
            continue;
        }
        if (ua < 0xD800 && ub < 0xD800)
            return ua < ub;
        bool loneA = false;
        bool loneB = false;
        const char32_t ca = nextScalar(av, ia, loneA);
        const char32_t cb = nextScalar(bv, ib, loneB);
        if (loneA || loneB)
            return a.toUtf8() < b.toUtf8();
        if (ca != cb)
            return ca < cb;
    }
    return ia == an && ib < bn;
}

void writeHexBytes(const QByteArray& digest, char* out) noexcept
{
    static constexpr char Hex[] = "0123456789abcdef";
    const auto* src = reinterpret_cast<const unsigned char*>(digest.constData());
    const qsizetype n = digest.size();
    for (qsizetype i = 0; i < n; ++i) {
        out[i * 2] = Hex[src[i] >> 4];
        out[i * 2 + 1] = Hex[src[i] & 0x0f];
    }
}

struct Walker
{
    const Limits& limits;
    QList<TreeFile> files;
    qint64 total = 0;
    QString error;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    std::array<char, 65536> readBuf{};

    /// Hashes the open directory @p fd, whose path in the tree is @p prefix.
    /// Every open is relative to its directory and follows no link, so a link
    /// that appears while it runs is never followed.
    void walk(int fd, const QString& prefix, int depth)
    {
        if (depth > MaxDepth) {
            ::close(fd);
            error = QStringLiteral("the tree is deeper than %1 directories").arg(MaxDepth);
            return;
        }
        DIR* dir = ::fdopendir(fd);
        if (!dir) {
            ::close(fd);
            error = QStringLiteral("cannot read the directory %1").arg(prefix.isEmpty() ? QStringLiteral(".") : prefix);
            return;
        }
        QList<QByteArray> names;
        while (const dirent* entry = ::readdir(dir)) {
            const QByteArray name(entry->d_name);
            if (name != "." && name != "..")
                names.append(name);
        }
        std::sort(names.begin(), names.end());
        for (const QByteArray& name : std::as_const(names)) {
            if (!error.isEmpty())
                break;
            const QString path = prefix + QString::fromUtf8(name);
            if (std::any_of(name.cbegin(), name.cend(), [](char c) {
                    return static_cast<unsigned char>(c) < 0x20 || c == 0x7f || c == '\\';
                })) {
                error = QStringLiteral("the file name %1 holds a control character or a backslash").arg(path);
                break;
            }
            const int child = ::openat(::dirfd(dir), name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            if (child < 0) {
                error = errno == ELOOP ? QStringLiteral("%1 is a symbolic link").arg(path)
                                       : QStringLiteral("cannot open %1").arg(path);
                break;
            }
            struct stat info{};
            if (::fstat(child, &info) != 0) {
                ::close(child);
                error = QStringLiteral("cannot read %1").arg(path);
                break;
            }
            if (S_ISDIR(info.st_mode)) {
                walk(child, path + QLatin1Char('/'), depth + 1); // takes child
            } else if (S_ISREG(info.st_mode)) {
                file(child, path, info.st_size);
                ::close(child);
            } else {
                ::close(child);
                error = QStringLiteral("%1 is not a regular file or a directory").arg(path);
            }
        }
        ::closedir(dir);
    }

    void file(int fd, const QString& path, qint64 size)
    {
        if (files.size() >= limits.maxFiles) {
            error = QStringLiteral("the tree has more than %1 files").arg(limits.maxFiles);
            return;
        }
        if (size > limits.maxFileBytes || total + size > limits.maxTotalBytes) {
            error = QStringLiteral("%1 passes the size limits of a package").arg(path);
            return;
        }
        hash.reset();
        qint64 read = 0;
        for (;;) {
            const ssize_t n = ::read(fd, readBuf.data(), readBuf.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0) {
                error = QStringLiteral("cannot read %1").arg(path);
                return;
            }
            if (n == 0)
                break;
            read += n;
            if (read > size) {
                error = QStringLiteral("%1 changed while it was hashed").arg(path);
                return;
            }
            hash.addData(QByteArrayView(readBuf.data(), n));
        }
        if (read != size) {
            error = QStringLiteral("%1 changed while it was hashed").arg(path);
            return;
        }
        total += size;
        files.append({path, size, hash.result()});
    }
};
} // namespace

QString Tree::compute(const QString& directory, const Limits& limits, Tree& out)
{
    out = {};
    const int fd = ::open(QFile::encodeName(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return QStringLiteral("cannot open the package directory %1").arg(directory);
    Walker walker{limits, {}, 0, {}};
    walker.walk(fd, QString(), 0);
    if (!walker.error.isEmpty())
        return walker.error;
    // Paths with '/' sort like their UTF-8 bytes once each name was sorted,
    // except where one name is a prefix of another: sort them again.
    std::sort(walker.files.begin(), walker.files.end(), [](const TreeFile& a, const TreeFile& b) {
        return utf8Less(a.path, b.path);
    });
    out.files = std::move(walker.files);
    out.hash = hashOf(out.files);
    return {};
}

QString Tree::hashOf(const QList<TreeFile>& files)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char hexBuf[64];
    char sizeBuf[32];
    // ASCII paths up to 256 bytes encode on the stack. Longer or non-ASCII
    // paths spill to QString::toUtf8().
    char pathBuf[256];
    for (const TreeFile& file : files) {
        if (file.sha256.size() == 32) {
            writeHexBytes(file.sha256, hexBuf);
            hash.addData(QByteArrayView(hexBuf, 64));
        } else {
            hash.addData(file.sha256.toHex());
        }
        sizeBuf[0] = ' ';
        const auto [ptr, ec] = std::to_chars(sizeBuf + 1, sizeBuf + sizeof(sizeBuf) - 1, file.size);
        Q_ASSERT(ec == std::errc{});
        *ptr = ' ';
        hash.addData(QByteArrayView(sizeBuf, static_cast<qsizetype>((ptr + 1) - sizeBuf)));

        const qsizetype pathLen = file.path.size();
        if (pathLen <= qsizetype(sizeof(pathBuf))) {
            const QChar* chars = file.path.constData();
            bool ascii = true;
            for (qsizetype i = 0; i < pathLen; ++i) {
                const char16_t ch = chars[i].unicode();
                if (ch > 0x7f) {
                    ascii = false;
                    break;
                }
                pathBuf[i] = static_cast<char>(ch);
            }
            if (ascii) {
                hash.addData(QByteArrayView(pathBuf, pathLen));
            } else {
                hash.addData(file.path.toUtf8());
            }
        } else {
            hash.addData(file.path.toUtf8());
        }
        hash.addData(QByteArrayView("\n", 1));
    }
    const QByteArray digest = hash.result();
    Q_ASSERT(digest.size() == 32);
    char outBuf[7 + 64];
    std::memcpy(outBuf, "sha256-", 7);
    writeHexBytes(digest, outBuf + 7);
    return QString::fromLatin1(outBuf, sizeof(outBuf));
}

const TreeFile* Tree::find(const QString& path) const
{
    const auto it = std::lower_bound(files.cbegin(), files.cend(), path, [](const TreeFile& f, const QString& p) {
        return utf8Less(f.path, p);
    });
    return it != files.cend() && it->path == path ? &*it : nullptr;
}

bool isTreeHash(const QString& hash)
{
    if (hash.size() != 71 || !QStringView(hash).startsWith(QLatin1StringView("sha256-")))
        return false;
    const QChar* data = hash.constData();
    for (qsizetype i = 7; i < 71; ++i) {
        const char16_t ch = data[i].unicode();
        if (!((ch >= u'0' && ch <= u'9') || (ch >= u'a' && ch <= u'f')))
            return false;
    }
    return true;
}

} // namespace PhosphorPackages
