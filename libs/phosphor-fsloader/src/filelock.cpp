// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/FileLock.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <limits>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace PhosphorFsLoader {

namespace {

Q_LOGGING_CATEGORY(lcFileLock, "phosphorfsloader.filelock")

/// Upper bound on immediate retries when an unlink race swaps the inode at
/// `m_lockPath` between `open()` and `flock()`, even when `timeoutMs == 0`.
constexpr int kMaxZeroTimeoutInodeRetries = 8;

/// Maximum backoff slice between non-blocking `flock()` attempts.
constexpr int kMaxBackoffMs = 10;

/// See FileLock::setDefaultTimeout().
std::atomic<int> s_defaultTimeoutMs{FileLock::DefaultTimeoutMs};
/// See FileLock::ScopedTimeout. Negative without one.
thread_local int t_scopedTimeoutMs = -1;

int clampedMs(std::chrono::milliseconds timeout) noexcept
{
    using std::chrono::milliseconds;
    return static_cast<int>(
        std::clamp(timeout, milliseconds::zero(), milliseconds(std::numeric_limits<int>::max())).count());
}

bool matchesPathInode(int fd, const char* encodedPath) noexcept
{
    struct stat fdStat{};
    struct stat pathStat{};
    if (::fstat(fd, &fdStat) != 0 || ::lstat(encodedPath, &pathStat) != 0) {
        return false;
    }
    return fdStat.st_dev == pathStat.st_dev && fdStat.st_ino == pathStat.st_ino;
}

} // namespace

FileLock::FileLock(QString targetPath)
{
    if (!targetPath.isEmpty()) {
        m_lockPath = QDir::cleanPath(targetPath) + QStringLiteral(".lock");
        m_encodedLockPath = QFile::encodeName(m_lockPath);
    }
}

FileLock::~FileLock()
{
    unlock();
}

FileLock::FileLock(FileLock&& other) noexcept
    : m_lockPath(std::move(other.m_lockPath))
    , m_encodedLockPath(std::move(other.m_encodedLockPath))
    , m_fd(std::exchange(other.m_fd, -1))
    , m_timedOut(std::exchange(other.m_timedOut, false))
{
}

FileLock& FileLock::operator=(FileLock&& other) noexcept
{
    if (this != &other) {
        unlock();
        m_lockPath = std::move(other.m_lockPath);
        m_encodedLockPath = std::move(other.m_encodedLockPath);
        m_fd = std::exchange(other.m_fd, -1);
        m_timedOut = std::exchange(other.m_timedOut, false);
    }
    return *this;
}

void FileLock::setDefaultTimeout(std::chrono::milliseconds timeout) noexcept
{
    s_defaultTimeoutMs.store(clampedMs(timeout));
}

FileLock::ScopedTimeout::ScopedTimeout(std::chrono::milliseconds timeout) noexcept
    : m_previousMs(std::exchange(t_scopedTimeoutMs, clampedMs(timeout)))
{
}

FileLock::ScopedTimeout::~ScopedTimeout()
{
    t_scopedTimeoutMs = m_previousMs;
}

std::chrono::milliseconds FileLock::defaultTimeout() noexcept
{
    return std::chrono::milliseconds(t_scopedTimeoutMs >= 0 ? t_scopedTimeoutMs : s_defaultTimeoutMs.load());
}

bool FileLock::tryLock()
{
    return tryLock(static_cast<int>(defaultTimeout().count()));
}

bool FileLock::tryLock(int timeoutMs)
{
    m_timedOut = false;
    if (m_fd >= 0) {
        return true;
    }
    if (m_lockPath.isEmpty() || m_encodedLockPath.isEmpty()) {
        return false;
    }

    const QDir parentDir = QFileInfo(m_lockPath).absoluteDir();
    if (!parentDir.exists() && !parentDir.mkpath(QStringLiteral("."))) {
        qCWarning(lcFileLock) << "Failed to create lock directory" << parentDir.absolutePath();
        return false;
    }

    const int clampedTimeoutMs = std::max(0, timeoutMs);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(clampedTimeoutMs);
    int sleepMs = 1;
    int zeroTimeoutInodeRetries = 0;
    int consecutiveInodeMismatches = 0;

    for (;;) {
        int fd = -1;
        do {
            fd = ::open(m_encodedLockPath.constData(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
        } while (fd < 0 && errno == EINTR);

        if (fd < 0) {
            qCWarning(lcFileLock) << "Failed to open lock file" << m_lockPath << "errno:" << errno;
            return false;
        }

        bool acquired = false;
        for (;;) {
            if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
                acquired = true;
                break;
            }
            if (errno == EINTR) {
                continue;
            }
#if EWOULDBLOCK != EAGAIN
            const bool wouldBlock = (errno == EWOULDBLOCK || errno == EAGAIN);
#else
            const bool wouldBlock = (errno == EWOULDBLOCK);
#endif
            if (!wouldBlock) {
                const int err = errno;
                ::close(fd);
                qCWarning(lcFileLock) << "flock failed on" << m_lockPath << "errno:" << err;
                return false;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                ::close(fd);
                m_timedOut = true;
                return false;
            }
            const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            const int waitMs = static_cast<int>(std::min<int64_t>(sleepMs, std::max<int64_t>(1, remainingMs)));
            std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
            sleepMs = std::min(sleepMs * 2, kMaxBackoffMs);
        }

        if (!acquired) {
            ::close(fd);
            return false;
        }

        // Verify the locked descriptor still names the live directory entry.
        // If a previous holder unlinked the sidecar before closing, drop this
        // orphaned descriptor and reopen the live path.
        if (matchesPathInode(fd, m_encodedLockPath.constData())) {
            m_fd = fd;
            return true;
        }

        ::close(fd);
        ++consecutiveInodeMismatches;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            if (zeroTimeoutInodeRetries >= kMaxZeroTimeoutInodeRetries) {
                m_timedOut = true; // Each of these files had another holder just before.
                return false;
            }
            ++zeroTimeoutInodeRetries;
        } else if (consecutiveInodeMismatches > 2) {
            const auto remainingUs = std::chrono::duration_cast<std::chrono::microseconds>(deadline - now).count();
            const int64_t waitUs = std::min<int64_t>(1000, std::max<int64_t>(1, remainingUs));
            std::this_thread::sleep_for(std::chrono::microseconds(waitUs));
        }
    }
}

void FileLock::unlock() noexcept
{
    if (m_fd < 0) {
        return;
    }
    // Unlink BEFORE closing so only the holder of the exclusive lock removes
    // the entry, and only if the path still points at our locked inode.
    if (matchesPathInode(m_fd, m_encodedLockPath.constData())) {
        (void)::unlink(m_encodedLockPath.constData());
    }
    ::close(m_fd);
    m_fd = -1;
}

FileLock FileLock::acquire(QString targetPath, int timeoutMs)
{
    FileLock lock(std::move(targetPath));
    (void)lock.tryLock(timeoutMs);
    return lock;
}

FileLock FileLock::acquire(QString targetPath)
{
    return acquire(std::move(targetPath), static_cast<int>(defaultTimeout().count()));
}

} // namespace PhosphorFsLoader
