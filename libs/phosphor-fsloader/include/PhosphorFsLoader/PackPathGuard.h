// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <optional>
#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <sys/stat.h>
#endif

namespace PhosphorFsLoader {

/// What to do with a declared path that is already absolute.
enum class AbsolutePathPolicy {
    /// Do not trust it as-is: the path is still subject to the containment
    /// check, so only an absolute path that resolves INSIDE @p directory
    /// survives. Correct for anything a PACK FILE declares: a pack ships its
    /// own assets, so an absolute path outside the pack can only be a mistake
    /// or an escape.
    Reject,
    /// Accept it unchecked. Correct only for a RUNTIME override the user chose
    /// through a file picker or D-Bus, where an absolute path outside any pack
    /// is the entire point.
    Trust,
};

/// Resolve @p declaredPath against @p directory, refusing anything that lands
/// outside it. Returns nullopt on refusal, the resolved absolute path on
/// acceptance.
///
/// This exists because there is exactly one correct way to write this check and
/// it is easy to write a weaker one. Three properties matter:
///
///   * `QDir::filePath` / `absoluteFilePath` return an ABSOLUTE argument
///     unchanged and never normalize `..`, so neither is a containment check.
///   * A lexical comparison (`QDir::cleanPath`) does not resolve symlinks, so a
///     link inside the directory pointing out of it passes.
///   * Canonicalization returns empty for a path that does not exist YET. Simply
///     falling back to lexical there fails open, because a symlinked
///     intermediate component is invisible to a lexical compare — and a
///     not-yet-existing leaf is the live-reload case, not an edge case. So the
///     deepest existing ancestor is canonicalized and the missing tail
///     re-appended. The two domains are never mixed.
///
/// Subdirectories INSIDE @p directory stay legal, because containment is
/// checked on the resolved path rather than by refusing separators. A declared
/// name that resolves to the directory itself is refused: a directory is not a
/// file any consumer here can use.
///
/// Existence is deliberately NOT checked. Callers report a missing file with
/// their own diagnostics, and conflating "escaped" with "absent" would make
/// both harder to debug.
///
/// Returns the CLEANED resolved path, so two LEXICAL spellings of one file
/// (`./x` and `sub//x`) cannot reach watch keys, content signatures or
/// path-keyed caches as distinct strings. (A symlinked intermediate component
/// inside the pack can still yield a second spelling; only the canonical
/// target is validated, the lexical form is what is returned.)
[[nodiscard]] inline std::optional<QString> resolveWithinDirectory(const QString& declaredPath,
                                                                   const QString& directory, AbsolutePathPolicy policy)
{
    if (declaredPath.isEmpty() || directory.isEmpty()) {
        return std::nullopt;
    }

    const bool wasAbsolute = QDir::isAbsolutePath(declaredPath);
    if (wasAbsolute && policy == AbsolutePathPolicy::Trust) {
        // Cleaned like every other accepted return, so a trusted override cannot
        // reach watch keys and path-keyed caches in two spellings of one file.
        return QDir::cleanPath(declaredPath);
    }
    const QDir dir(directory);
    // `absoluteFilePath`, not `filePath`: a RELATIVE @p directory would otherwise
    // yield a relative result, breaking both the documented return contract and
    // the cache-dedupe rationale.
    const QString resolved = wasAbsolute ? declaredPath : dir.absoluteFilePath(declaredPath);

    const QString absDirPath = dir.absolutePath();
    const QString lexicalRoot = QDir::cleanPath(absDirPath);

#ifdef Q_OS_UNIX
    const auto posixRealpath = [](const char* path) -> std::optional<QString> {
        char resolvedBuf[PATH_MAX];
        if (::realpath(path, resolvedBuf) != nullptr) {
            return QFile::decodeName(resolvedBuf);
        }
        return std::nullopt;
    };

    const QByteArray encodedDir = QFile::encodeName(absDirPath);
    const QString canonicalRoot = (encodedDir.startsWith('/') && encodedDir.size() < PATH_MAX)
        ? posixRealpath(encodedDir.constData()).value_or(QString())
        : QFileInfo(absDirPath).canonicalFilePath();
#else
    const QString canonicalRoot = QFileInfo(absDirPath).canonicalFilePath();
#endif

    const auto canonicalise = [](const QString& path) -> std::optional<QString> {
        const QString cleaned = QDir::cleanPath(path);
#ifdef Q_OS_UNIX
        const QByteArray encoded = QFile::encodeName(cleaned);
        if (encoded.startsWith('/') && encoded.size() < PATH_MAX) {
            char buf[PATH_MAX];
            std::memcpy(buf, encoded.constData(), static_cast<std::size_t>(encoded.size()) + 1);
            qsizetype len = encoded.size();
            char resolvedBuf[PATH_MAX];

            for (;;) {
                if (::realpath(buf, resolvedBuf) != nullptr) {
                    const QString canonical = QFile::decodeName(resolvedBuf);
                    if (len == encoded.size()) {
                        return canonical;
                    }
                    // The stripped tail is a contiguous suffix of `encoded`
                    // starting at `len` (zero per-segment allocations).
                    qsizetype tailOff = len;
                    if (canonical.endsWith(QLatin1Char('/')) && encoded.at(tailOff) == '/') {
                        ++tailOff;
                    }
                    const QString tail = QFile::decodeName(
                        QByteArray::fromRawData(encoded.constData() + tailOff, encoded.size() - tailOff));
                    QString joined;
                    joined.reserve(canonical.size() + 1 + tail.size());
                    joined.append(canonical);
                    if (!canonical.endsWith(QLatin1Char('/')) && !tail.startsWith(QLatin1Char('/'))) {
                        joined.append(QLatin1Char('/'));
                    }
                    joined.append(tail);
                    return QDir::cleanPath(joined);
                }
                const int err = errno;
                if (err == ELOOP) {
                    return std::nullopt;
                }
                // Check whether the current path is a dangling symlink before
                // climbing past it.
                struct stat st{};
                if (::lstat(buf, &st) == 0 && S_ISLNK(st.st_mode)) {
                    return std::nullopt;
                }
                if (err != ENOENT && err != ENOTDIR) {
                    return std::nullopt;
                }
                qsizetype slash = len - 1;
                while (slash >= 0 && buf[slash] != '/') {
                    --slash;
                }
                if (slash < 0 || slash + 1 >= len) {
                    return std::nullopt;
                }
                if (slash == 0) {
                    buf[1] = '\0';
                    len = 1;
                } else {
                    buf[slash] = '\0';
                    len = slash;
                }
            }
        }
#endif
        QString current = cleaned;
        QStringList tailReversed;
        // Bounded by the component count: each iteration strips one component.
        for (;;) {
            const QFileInfo info(current);
            const QString canonical = info.canonicalFilePath();
            if (!canonical.isEmpty()) {
                // Up to Qt 6.11, canonicalFilePath() returns a symlink cycle
                // verbatim instead of empty. Probe each component so every Qt
                // version refuses cycles identically.
                for (QString probe = canonical;;) {
                    const QFileInfo probeInfo(probe);
                    if (probeInfo.isSymLink()) {
                        return std::nullopt;
                    }
                    const QString probeParent = probeInfo.absolutePath();
                    if (probeParent.isEmpty() || probeParent == probe) {
                        break;
                    }
                    probe = probeParent;
                }
                if (tailReversed.isEmpty()) {
                    return canonical;
                }
                qsizetype totalSize = canonical.size();
                for (const QString& seg : std::as_const(tailReversed)) {
                    totalSize += 1 + seg.size();
                }
                QString joined;
                joined.reserve(totalSize);
                joined.append(canonical);
                for (auto it = tailReversed.crbegin(); it != tailReversed.crend(); ++it) {
                    if (!joined.endsWith(QLatin1Char('/'))) {
                        joined.append(QLatin1Char('/'));
                    }
                    joined.append(*it);
                }
                return QDir::cleanPath(joined);
            }
            if (info.isSymLink()) {
                return std::nullopt;
            }
            const QString parent = info.absolutePath();
            const QString name = info.fileName();
            if (name.isEmpty() || parent.isEmpty() || parent == current) {
                return std::nullopt;
            }
            tailReversed.append(name);
            current = parent;
        }
    };

    // Never mix domains: compare canonical against canonical, and only fall back
    // to lexical-vs-lexical when the ROOT itself cannot be canonicalized.
    const bool useCanonical = !canonicalRoot.isEmpty();
    QString target;
    if (useCanonical) {
        const auto canonicalTarget = canonicalise(resolved);
        if (!canonicalTarget) {
            return std::nullopt;
        }
        target = *canonicalTarget;
    } else {
        target = QDir::cleanPath(resolved);
    }
    const QString root = useCanonical ? canonicalRoot : lexicalRoot;

    // `root + '/'` unless root already ends in one, so a directory of "/" does
    // not become "//" and refuse everything.
    const QString prefix = root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
    if (target == root || !target.startsWith(prefix)) {
        return std::nullopt;
    }
    // The CLEANED form, so `./x.frag` and `sub//x.frag` do not reach watch keys,
    // content signatures and path-keyed caches as distinct strings for one file.
    return QDir::cleanPath(resolved);
}

} // namespace PhosphorFsLoader
