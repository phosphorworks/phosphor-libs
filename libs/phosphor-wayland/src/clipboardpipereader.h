// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QByteArray>

#include <pthread.h>

#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace PhosphorWayland {

/// Reads pipes to their end in a thread of its own. The clipboard and the drags of other programs use it.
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

    /// The two ends of a pipe. Its owner closes them.
    struct Ends
    {
        int read = -1;
        int write = -1;
    };

    /// A pipe for add() and for the request to the other program, or the errno. The other program gets the write end,
    /// and one that does not expect a full pipe would stop there, so only the read end does not block.
    ///
    /// The library of Wayland copies the write end for the request. When the system has no file for that copy, the
    /// connection ends, and Qt ends the program. So there is no pipe when only its two ends have a place. Send the
    /// request before anything else opens a file.
    static std::expected<Ends, int> makePipe();

    /// Starts the thread. Returns nullptr, with the reason in errno, when the system
    /// gives no file or no thread.
    static std::unique_ptr<ClipboardPipeReader> create();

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
    /// More than @p maxBytes end the read as TooLarge.
    void add(quint64 id, int fd, qint64 maxBytes);

    /// Closes the pipe of @p id, in the thread. A result that is already there stays.
    void cancel(quint64 id);

    /// The next result. Each one makes resultFd() readable once, so take one for each time.
    std::optional<Result> takeResult();

private:
    struct Pipe
    {
        quint64 id = 0;
        int fd = -1;
        qint64 maxBytes = 0;
        QByteArray data;
    };

    ClipboardPipeReader() = default;

    bool start();
    void run();
    bool readSome(Pipe& pipe);
    void finish(Pipe& pipe, End end, int error = 0);

    int m_wakeFd = -1;
    int m_resultFd = -1;
    pthread_t m_thread{};
    bool m_isRunning = false;

    // The mutex guards what the two threads share.
    std::mutex m_mutex;
    bool m_isStopping = false;
    std::vector<Pipe> m_added;
    std::vector<quint64> m_canceled;
    std::deque<Result> m_results;
};

} // namespace PhosphorWayland
