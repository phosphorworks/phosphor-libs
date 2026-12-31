// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "clipboardpipereader.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <thread>
#include <utility>

namespace PhosphorWayland {

namespace {

void addOne(int eventFd)
{
    const quint64 one = 1;
    while (::write(eventFd, &one, sizeof(one)) < 0 && errno == EINTR) { }
}

bool takeOne(int eventFd)
{
    quint64 count = 0;
    ssize_t n = 0;
    do {
        n = ::read(eventFd, &count, sizeof(count));
    } while (n < 0 && errno == EINTR);
    return n > 0;
}

void closeFd(int& fd)
{
    if (fd >= 0) {
        ::close(std::exchange(fd, -1));
    }
}

/// All signals but the ones of a fault in the thread itself.
sigset_t signalsOfTheProgram()
{
    sigset_t signals;
    sigfillset(&signals);
    for (const int fault : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP, SIGSYS}) {
        sigdelset(&signals, fault);
    }
    return signals;
}

} // namespace

std::expected<ClipboardPipeReader::Ends, int> ClipboardPipeReader::makePipe()
{
    std::array<int, 2> fds{-1, -1};
    int copy = -1;
    if (::pipe2(fds.data(), O_CLOEXEC) != 0 || ::fcntl(fds[0], F_SETFL, O_NONBLOCK) == -1
        || (copy = ::fcntl(fds[1], F_DUPFD_CLOEXEC, 0)) == -1) {
        const int error = errno;
        for (int& fd : fds) {
            closeFd(fd);
        }
        return std::unexpected(error);
    }
    // It kept the place for the copy of the request.
    ::close(copy);
    return Ends{fds[0], fds[1]};
}

std::unique_ptr<ClipboardPipeReader> ClipboardPipeReader::create()
{
    std::unique_ptr<ClipboardPipeReader> reader(new ClipboardPipeReader);
    if (!reader->start()) {
        const int error = errno;
        reader.reset();
        errno = error;
    }
    return reader;
}

ClipboardPipeReader::~ClipboardPipeReader()
{
    if (m_isRunning) {
        {
            const std::scoped_lock lock(m_mutex);
            m_isStopping = true;
        }
        addOne(m_wakeFd);
        pthread_join(m_thread, nullptr);
    }
    for (Pipe& pipe : m_added) {
        closeFd(pipe.fd);
    }
    closeFd(m_wakeFd);
    closeFd(m_resultFd);
}

bool ClipboardPipeReader::start()
{
    m_wakeFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (m_wakeFd < 0) {
        return false;
    }
    m_resultFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK | EFD_SEMAPHORE);
    if (m_resultFd < 0) {
        return false;
    }
    // A thread takes the blocked signals of the one that starts it.
    const sigset_t blocked = signalsOfTheProgram();
    sigset_t before;
    pthread_sigmask(SIG_BLOCK, &blocked, &before);
    // Not std::thread: this library has no exceptions, so it would end the program when the system gives no thread.
    const int error = pthread_create(
        &m_thread, nullptr,
        [](void* self) -> void* {
            static_cast<ClipboardPipeReader*>(self)->run();
            return nullptr;
        },
        this);
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
    if (error != 0) {
        errno = error;
        return false;
    }
    m_isRunning = true;
    pthread_setname_np(m_thread, "clipboard-read");
    return true;
}

void ClipboardPipeReader::add(quint64 id, int fd, qint64 maxBytes)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_added.push_back({id, fd, maxBytes, {}});
    }
    addOne(m_wakeFd);
}

void ClipboardPipeReader::cancel(quint64 id)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_canceled.push_back(id);
    }
    addOne(m_wakeFd);
}

std::optional<ClipboardPipeReader::Result> ClipboardPipeReader::takeResult()
{
    if (!takeOne(m_resultFd)) {
        return std::nullopt;
    }
    const std::scoped_lock lock(m_mutex);
    Result result = std::move(m_results.front());
    m_results.pop_front();
    return result;
}

void ClipboardPipeReader::run()
{
    std::vector<Pipe> pipes;
    std::vector<pollfd> polled;
    for (;;) {
        polled.assign(1, {m_wakeFd, POLLIN, 0});
        for (const Pipe& pipe : pipes) {
            polled.push_back({pipe.fd, POLLIN, 0});
        }
        const bool isPolled = ::poll(polled.data(), polled.size(), -1) >= 0;
        if (isPolled) {
            // One part of each pipe in a round, so that no program keeps the others waiting.
            for (std::size_t i = 0; i < pipes.size(); ++i) {
                if (polled[i + 1].revents != 0 && !readSome(pipes[i])) {
                    closeFd(pipes[i].fd);
                }
            }
            std::erase_if(pipes, [](const Pipe& pipe) {
                return pipe.fd < 0;
            });
        } else if (const int error = errno; error != EINTR) {
            for (Pipe& pipe : pipes) {
                finish(pipe, End::Failed, error);
            }
            pipes.clear();
            // The system may need a moment, and the thread must not use a whole core until then.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        // Also when the system cannot wait for the files, or the end of the reader would never come here.
        if (!isPolled || polled.front().revents != 0) {
            takeOne(m_wakeFd);
            const std::scoped_lock lock(m_mutex);
            if (m_isStopping) {
                break;
            }
            for (Pipe& pipe : m_added) {
                pipes.push_back(std::move(pipe));
            }
            m_added.clear();
            // After the new pipes, because the same round can bring a read and its end.
            for (const quint64 id : m_canceled) {
                std::erase_if(pipes, [id](Pipe& pipe) {
                    if (pipe.id != id) {
                        return false;
                    }
                    closeFd(pipe.fd);
                    return true;
                });
            }
            m_canceled.clear();
        }
    }
    for (Pipe& pipe : pipes) {
        closeFd(pipe.fd);
    }
}

/// Reads what is there, up to one part. False when the read ended.
bool ClipboardPipeReader::readSome(Pipe& pipe)
{
    std::array<char, 64 * 1024> part;
    const ssize_t n = ::read(pipe.fd, part.data(), part.size());
    if (n < 0) {
        if (errno == EINTR || errno == EAGAIN) {
            return true;
        }
        finish(pipe, End::Failed, errno);
        return false;
    }
    if (n == 0) {
        finish(pipe, End::Complete);
        return false;
    }
    if (pipe.data.size() + n > pipe.maxBytes) {
        finish(pipe, End::TooLarge);
        return false;
    }
    pipe.data.append(part.data(), n);
    return true;
}

/// Closes the pipe before its result shows, so that a taken result has no open file.
void ClipboardPipeReader::finish(Pipe& pipe, End end, int error)
{
    closeFd(pipe.fd);
    {
        const std::scoped_lock lock(m_mutex);
        m_results.push_back({pipe.id, end, error, end == End::Complete ? std::move(pipe.data) : QByteArray()});
    }
    addOne(m_resultFd);
}

} // namespace PhosphorWayland
