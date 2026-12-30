// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QByteArray>

#include <pthread.h>

#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace PhosphorWayland {

/// Reads pipes to their end in a thread of its own.
///
/// The owner of the clipboard can be this program: Qt writes its content in the
/// GUI thread and waits there when the pipe is full. A read in the same thread
/// would then never come.
///
/// The thread knows only pipes and numbers, no Wayland object and no QObject. All
/// functions are for the thread that made the reader.
class ClipboardPipeReader
{
public:
    enum class End {
        Complete, ///< The other program closed its end. This is also so when it stopped in the middle.
        TooLarge,
        Failed,
    };

    struct Result
    {
        quint64 id = 0;
        End end = End::Complete;
        int error = 0; ///< The errno of a read that failed.
        QByteArray data; ///< Empty when the read is not complete.
    };

    /// Starts the thread. Returns nullptr, with the reason in errno, when the system
    /// gives no file or no thread. A pipe with more than @p maxBytes ends as TooLarge.
    static std::unique_ptr<ClipboardPipeReader> create(qint64 maxBytes);

    /// Ends the thread and closes each pipe. It waits for no other program.
    ~ClipboardPipeReader();

    ClipboardPipeReader(const ClipboardPipeReader&) = delete;
    ClipboardPipeReader& operator=(const ClipboardPipeReader&) = delete;

    /// Readable while a result waits for takeResult().
    int resultFd() const
    {
        return m_resultFd;
    }

    /// Reads @p fd, which must not block, and closes it. The result has the same @p id.
    void add(quint64 id, int fd);

    /// The next result. Each one makes resultFd() readable once, so take one for each time.
    std::optional<Result> takeResult();

private:
    struct Pipe
    {
        quint64 id = 0;
        int fd = -1;
        QByteArray data;
    };

    explicit ClipboardPipeReader(qint64 maxBytes);

    bool start();
    void run();
    bool readSome(Pipe& pipe);
    void finish(Pipe& pipe, End end, int error = 0);

    const qint64 m_maxBytes;
    int m_wakeFd = -1;
    int m_resultFd = -1;
    pthread_t m_thread{};
    bool m_isRunning = false;

    // The mutex guards what the two threads share.
    std::mutex m_mutex;
    bool m_isStopping = false;
    std::vector<Pipe> m_added;
    std::deque<Result> m_results;
};

} // namespace PhosphorWayland
