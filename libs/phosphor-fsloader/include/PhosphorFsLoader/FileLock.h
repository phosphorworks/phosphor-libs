// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorFsLoader/phosphorfsloader_export.h>

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <chrono>

namespace PhosphorFsLoader {

/**
 * @brief RAII POSIX advisory lock bound to a `<targetPath>.lock` sidecar file.
 *
 * Serializes concurrent multi-writer read-merge-write cycles across processes
 * and threads. Uses `flock(LOCK_EX)` on a dedicated sidecar file opened with
 * mode `0600` (`O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW`).
 *
 * Because `flock(2)` locks bind to an open file description on Linux:
 *   - Two threads in the same process that each open `<targetPath>.lock` get
 *     distinct open file descriptions and mutually exclude each other.
 *   - If a process crashes while holding the lock, the kernel releases the
 *     `flock` automatically on descriptor teardown with zero stale-lock files
 *     blocking future writers.
 *   - On normal release, the sidecar is unlinked while the exclusive lock is
 *     still held, and acquirers verify `fstat(fd) == lstat(path)` after
 *     locking so unlink races cannot break mutual exclusion and directories
 *     stay free of leftover `.lock` files.
 */
class PHOSPHORFSLOADER_EXPORT FileLock
{
public:
    /// Default acquisition timeout in milliseconds, until a program calls
    /// @c setDefaultTimeout().
    static constexpr int DefaultTimeoutMs = 5000;

    /// How long each lock of this process waits when the caller gives no time.
    /// The wait blocks the calling thread, so a program that must not stand
    /// still sets a short time at its start. A write that then fails is the
    /// matter of its caller: @c timedOut() tells that a later try can work.
    /// Zero tries once. Safe to call from any thread.
    static void setDefaultTimeout(std::chrono::milliseconds timeout) noexcept;
    static std::chrono::milliseconds defaultTimeout() noexcept;

    /// Another default time for the locks of the calling thread while the
    /// object lives. For example a zero for a save that a timer tries again,
    /// and a longer time for a step that must put an earlier write back.
    class PHOSPHORFSLOADER_EXPORT ScopedTimeout
    {
    public:
        explicit ScopedTimeout(std::chrono::milliseconds timeout) noexcept;
        ~ScopedTimeout();
        ScopedTimeout(const ScopedTimeout&) = delete;
        ScopedTimeout& operator=(const ScopedTimeout&) = delete;

    private:
        const int m_previousMs;
    };

    /// Construct an unlocked handle bound to `<targetPath>.lock`.
    /// Does not touch the filesystem until @c tryLock() is called.
    explicit FileLock(QString targetPath);

    /// Release the lock if held.
    ~FileLock();

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock(FileLock&& other) noexcept;
    FileLock& operator=(FileLock&& other) noexcept;

    /// Acquire the exclusive advisory lock, retrying up to @p timeoutMs
    /// milliseconds while contended (`0` attempts once without sleeping).
    /// Creates missing parent directories before opening the sidecar file.
    /// Returns `true` if this handle holds the lock on return.
    [[nodiscard]] bool tryLock(int timeoutMs);
    /// The same, with @c defaultTimeout().
    [[nodiscard]] bool tryLock();

    /// Release the lock if held and remove the sidecar file.
    void unlock() noexcept;

    /// Whether this handle currently holds the lock.
    bool isLocked() const noexcept
    {
        return m_fd >= 0;
    }

    /// Whether the last @c tryLock() gave up because other holders kept this
    /// handle from the lock until the time was over. False after another
    /// failure, such as a directory that is read-only.
    bool timedOut() const noexcept
    {
        return m_timedOut;
    }

    /// Path of the sidecar lock file (`<targetPath>.lock`), or empty if
    /// constructed with an empty target path.
    QString lockFilePath() const
    {
        return m_lockPath;
    }

    /// Convenience factory: construct a @c FileLock for @p targetPath and call
    /// @c tryLock(timeoutMs). Check @c isLocked() on the returned object.
    [[nodiscard]] static FileLock acquire(QString targetPath, int timeoutMs);
    /// The same, with @c defaultTimeout().
    [[nodiscard]] static FileLock acquire(QString targetPath);

private:
    QString m_lockPath;
    QByteArray m_encodedLockPath;
    int m_fd = -1;
    bool m_timedOut = false;
};

} // namespace PhosphorFsLoader
