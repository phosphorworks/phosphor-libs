// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "arguments.h"

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcProtocol.h>

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QList>
#include <QObject>
#include <QScopeGuard>
#include <QSet>
#include <QSocketNotifier>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <functional>
#include <optional>
#include <unistd.h>
#include <utility>
#include <vector>

namespace PhosphorIpcCli {

namespace {

// Self-pipe used by the SIGINT / SIGTERM handler to wake the Qt
// event loop. Signal handlers can't safely touch Qt state, but
// they can write a byte to the pipe; the QSocketNotifier on the
// read end wakes the loop and lets us end it from a normal Qt slot.
int g_signalFd[2] = {-1, -1};

void signalHandler(int /*signum*/)
{
    // Async-signal-safety rule: save+restore errno so handlers
    // don't corrupt errno on the interrupted thread mid-syscall.
    const int savedErrno = errno;
    char byte = 1;
    // Write end is non-blocking (see installSignalHandlers): if
    // the pipe is full the byte is dropped, which is fine, even
    // one pending byte is enough to wake the loop. EINTR is the
    // only condition we retry on.
    while (::write(g_signalFd[1], &byte, sizeof(byte)) == -1 && errno == EINTR) {
        // Retry on EINTR; ignore EAGAIN (pipe full = already woken).
    }
    errno = savedErrno;
}

// Undoes what installSignalHandlers set up: all of it at the end, or a part
// of it when a step fails.
void teardownSignalHandlers(bool sigintInstalled, bool sigtermInstalled)
{
    if (sigintInstalled) {
        struct sigaction sa{};
        sa.sa_handler = SIG_DFL;
        sigemptyset(&sa.sa_mask);
        ::sigaction(SIGINT, &sa, nullptr);
    }
    if (sigtermInstalled) {
        struct sigaction sa{};
        sa.sa_handler = SIG_DFL;
        sigemptyset(&sa.sa_mask);
        ::sigaction(SIGTERM, &sa, nullptr);
    }
    for (int& fd : g_signalFd) {
        if (fd != -1) {
            ::close(fd);
            fd = -1;
        }
    }
}

bool installSignalHandlers()
{
    if (::pipe(g_signalFd) != 0) {
        return false;
    }
    // FD_CLOEXEC on both ends so the pipe doesn't leak into a
    // future exec'd child; O_NONBLOCK on the write end so the
    // handler can never block in ::write. Treat any fcntl failure
    // as fatal so the comment on signalHandler() above stays
    // accurate; if O_NONBLOCK fails to apply, the handler is no
    // longer guaranteed non-blocking and a full pipe could deadlock
    // a signal-interrupted thread.
    for (int fd : g_signalFd) {
        const int flags = ::fcntl(fd, F_GETFD);
        if (flags == -1 || ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == -1) {
            teardownSignalHandlers(false, false);
            return false;
        }
    }
    const int writeFlags = ::fcntl(g_signalFd[1], F_GETFL);
    if (writeFlags == -1 || ::fcntl(g_signalFd[1], F_SETFL, writeFlags | O_NONBLOCK) == -1) {
        teardownSignalHandlers(false, false);
        return false;
    }
    // O_NONBLOCK on the read end too. Without this, the drain loop
    // in the SIGINT/SIGTERM lambda would block indefinitely on its
    // second read(): the first read returns the signal byte and the
    // loop continues; the second read blocks because the pipe is
    // empty AND this process still holds the write end (so no EOF).
    // The drain loop's EINTR/EAGAIN exit conditions assume a
    // non-blocking fd; without it Ctrl+C silently hangs the CLI.
    const int readFlags = ::fcntl(g_signalFd[0], F_GETFL);
    if (readFlags == -1 || ::fcntl(g_signalFd[0], F_SETFL, readFlags | O_NONBLOCK) == -1) {
        teardownSignalHandlers(false, false);
        return false;
    }
    // sigaction over std::signal: std::signal's re-arm semantics
    // are implementation-defined (BSD vs SysV historical split).
    // sigaction is portable. SA_RESTART avoids interrupting
    // syscalls in the main thread when SIGINT fires.
    //
    // Zero-init via {} so internal/reserved fields (sa_restorer
    // on glibc, padding) don't carry stack garbage into
    // sigaction(2); the man page explicitly warns against partial
    // init.
    struct sigaction sa{};
    sa.sa_handler = signalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (::sigaction(SIGINT, &sa, nullptr) != 0) {
        teardownSignalHandlers(false, false);
        return false;
    }
    if (::sigaction(SIGTERM, &sa, nullptr) != 0) {
        // SIGINT install succeeded; restore it to default before
        // returning so the partial install doesn't leak.
        teardownSignalHandlers(true, false);
        return false;
    }
    return true;
}

// How long the server can take to answer a request.
constexpr int AnswerMs = 2000;
constexpr int FirstRetryMs = 50;
constexpr int LastRetryMs = 2000;

QString commandName()
{
    return QStringLiteral("subscribe");
}

QString everyEvent()
{
    return QStringLiteral("*");
}

struct SubscribeWords
{
    // Target and event, or `*` for each event of the target.
    QList<std::pair<QString, QString>> events = {};
    // 0: no limit.
    int count = 0;
    int timeoutMs = 0;
    bool initial = false;
    bool reconnect = false;
};

std::optional<SubscribeWords> parseSubscribeWords(QStringList words, QString* error)
{
    SubscribeWords result;
    const QString count = stripOption(words, QLatin1StringView("--count"), {}, QLatin1StringView("number"), error);
    if (!error->isEmpty()) {
        return std::nullopt;
    }
    if (!count.isEmpty()) {
        bool ok = false;
        result.count = count.toInt(&ok);
        if (!ok || result.count < 1) {
            *error = QStringLiteral("--count expects a whole number from 1, got '%1'").arg(count);
            return std::nullopt;
        }
    }
    const QString timeout = stripOption(words, QLatin1StringView("--timeout"), {}, QLatin1StringView("seconds"), error);
    if (!error->isEmpty()) {
        return std::nullopt;
    }
    if (!timeout.isEmpty()) {
        const std::optional<int> timeoutMs = parseTimeout(timeout, error);
        if (!timeoutMs) {
            return std::nullopt;
        }
        result.timeoutMs = *timeoutMs;
    }
    for (const QString& word : std::as_const(words)) {
        if (word == QLatin1String("--initial")) {
            result.initial = true;
            continue;
        }
        if (word == QLatin1String("--reconnect")) {
            result.reconnect = true;
            continue;
        }
        std::pair<QString, QString> event;
        if (!splitDotted(word, &event.first, &event.second)) {
            *error = word.startsWith(QLatin1Char('-'))
                ? QStringLiteral("unknown option '%1'").arg(word)
                : QStringLiteral("an event must be in the form <target>.<event>, got '%1'").arg(word);
            return std::nullopt;
        }
        if (!result.events.contains(event)) {
            result.events.append(event);
        }
    }
    if (result.events.isEmpty()) {
        *error = QStringLiteral("expects one or more <target>.<event>, or <target>.* for each event of a target");
        return std::nullopt;
    }
    // The server takes one subscription to an event.
    const QList<std::pair<QString, QString>> all = result.events;
    result.events.removeIf([&all](const std::pair<QString, QString>& event) {
        return event.second != everyEvent() && all.contains(std::pair(event.first, everyEvent()));
    });
    return result;
}

PhosphorIpc::IpcReply ownError(const char* code, const QString& message)
{
    PhosphorIpc::IpcReply error;
    error.errorCode = QString::fromLatin1(code);
    error.errorMessage = message;
    return error;
}

// The subscriptions of one run. IpcReconnectingClient does not fit. It knows
// no `*`, which each new server can answer in another way, and no query. It
// also writes the errors of the server to the log, without the filter of the
// terminal.
class Subscriber : public QObject
{
public:
    Subscriber(const SubscribeWords& words, const QString& socketPath, const Output& output)
        : m_words(words)
        , m_socketPath(socketPath)
        , m_output(output)
    {
        for (const auto& [target, event] : words.events) {
            m_sources.push_back({.target = target, .event = event});
        }
        m_client.setConnectTimeout(AnswerMs);
        m_retry.setSingleShot(true);
        m_limit.setSingleShot(true);
        connect(&m_limit, &QTimer::timeout, this, [this] {
            if (!m_code && std::exchange(m_isWaiting, false)) {
                std::exchange(m_onLate, {})();
            }
        });
        connect(&m_client, &PhosphorIpc::IpcClient::connected, this, [this] {
            m_wasConnected = true;
            m_isOpen = true;
            startSources();
        });
        connect(&m_client, &PhosphorIpc::IpcClient::closed, this, [this](const QString& reason) {
            onClosed(reason);
        });
        connect(&m_client, &PhosphorIpc::IpcClient::eventReceived, this,
                [this](qint64 id, const QString& target, const QString& name, const QJsonArray& args) {
                    onEvent(id, target, name, args);
                });
        connect(&m_client, &PhosphorIpc::IpcClient::subscriptionEnded, this,
                [this](qint64 id, const PhosphorIpc::IpcReply& error) {
                    for (Source& source : m_sources) {
                        const auto ended = std::find_if(source.subscriptions.cbegin(), source.subscriptions.cend(),
                                                        [id](const Subscription& subscription) {
                                                            return subscription.id == id;
                                                        });
                        if (ended != source.subscriptions.cend()) {
                            source.subscriptions.erase(ended);
                            fail(source, error);
                            return;
                        }
                    }
                });
        connect(&m_retry, &QTimer::timeout, this, [this] {
            if (m_client.state() == PhosphorIpc::IpcClient::State::Unconnected) {
                if (m_isOpen) {
                    // closed() of the last connection comes next, and starts
                    // the timer again.
                    return;
                }
                m_wasConnected = false;
                m_client.connectToServer(m_socketPath);
            } else if (m_client.state() == PhosphorIpc::IpcClient::State::Connected) {
                startSources();
            }
        });
    }

    // Runs until something ends it, and returns the exit code.
    int run()
    {
        if (m_words.timeoutMs > 0) {
            QTimer::singleShot(m_words.timeoutMs, this, [this] {
                onTimeout();
            });
        }
        m_client.connectToServer(m_socketPath);
        m_loop.exec();
        return m_code.value_or(ExitError);
    }

    // The first code counts, and nothing is printed after it.
    void finish(int code)
    {
        if (!m_code) {
            m_code = code;
            m_loop.quit();
        }
    }

    // Ctrl+C or SIGTERM. It is the normal end, but not when --count waits for
    // more events: a script must see that they did not come.
    void onInterrupt()
    {
        if (m_code) {
            return;
        }
        if (m_words.count > 0) {
            finish(failWith(commandName(),
                            QStringLiteral("interrupted after %1 of %2 events").arg(m_count).arg(m_words.count),
                            ExitError));
        } else {
            finish(ExitSuccess);
        }
    }

private:
    // One event of a source. A failure removes it.
    struct Subscription
    {
        QString event;
        // The function that returns the state, for --initial.
        QString query;
        int answerMs = 0;
        // The one with the lowest number goes out first, so that the tries for
        // one event do not keep back another one.
        int order = 0;
        // 0: the request did not go out yet.
        qint64 id = 0;
    };

    // One word of the command line.
    struct Source
    {
        QString target;
        QString event;
        std::vector<Subscription> subscriptions = {};
        // The next try can start.
        bool isDue = false;
        // `subscriptions` has each event.
        bool isComplete = false;
    };

    // One request waits at a time. A query can hold the server, and then the
    // time of a later request would end although the server does not hang.
    void startRequest(int answerMs, std::function<void()> onLate)
    {
        ++m_lastRequest;
        m_isWaiting = true;
        m_onLate = std::move(onLate);
        m_limit.start(answerMs);
    }

    // Whether the answer is the one that the program waits for.
    bool endRequest(int request)
    {
        if (m_code || !m_isWaiting || request != m_lastRequest) {
            return false;
        }
        m_isWaiting = false;
        m_limit.stop();
        return true;
    }

    static QString noAnswer(int milliseconds)
    {
        return QStringLiteral("timed out waiting for response (%1ms)").arg(milliseconds);
    }

    // The router did not answer a request that runs no function, so the server
    // hangs.
    void onServerHangs()
    {
        if (m_words.reconnect) {
            m_closeReason = noAnswer(AnswerMs);
            m_client.close();
        } else {
            finish(failWith(commandName(), noAnswer(AnswerMs), ExitTimeout));
        }
    }

    void startSources()
    {
        for (Source& source : m_sources) {
            source.isDue = !source.isComplete;
        }
        sendNext();
    }

    // The next request, when none waits. The lists do not change while one
    // waits, except that the end of a subscription removes it.
    void sendNext()
    {
        if (m_code || m_isWaiting || !m_isOpen || m_client.state() != PhosphorIpc::IpcClient::State::Connected) {
            return;
        }
        if (std::exchange(m_checksServer, false)) {
            startRequest(AnswerMs, [this] {
                onServerHangs();
            });
            m_client.list([this, request = m_lastRequest](const PhosphorIpc::IpcReply& /*reply*/) {
                if (endRequest(request)) {
                    sendNext();
                }
            });
            return;
        }
        for (Source& source : m_sources) {
            if (!std::exchange(source.isDue, false)) {
                continue;
            }
            if (source.event == everyEvent() || m_words.initial) {
                requestSchema(source);
                return;
            }
            source.isComplete = true;
            add(source, {.event = source.event, .query = {}, .answerMs = AnswerMs});
        }
        // Those with a query are the last ones, because it can take its time.
        const auto rank = [](const Subscription& subscription) {
            return std::pair(!subscription.query.isEmpty(), subscription.order);
        };
        Source* nextSource = nullptr;
        Subscription* next = nullptr;
        for (Source& source : m_sources) {
            for (Subscription& subscription : source.subscriptions) {
                if (subscription.id == 0 && (!next || rank(subscription) < rank(*next))) {
                    nextSource = &source;
                    next = &subscription;
                }
            }
        }
        if (next) {
            subscribe(*nextSource, *next);
            return;
        }
        if (std::all_of(m_sources.cbegin(), m_sources.cend(), [](const Source& source) {
                return source.isComplete;
            })) {
            m_wasReady = true;
            m_retryMs = FirstRetryMs;
            m_told.clear();
        }
    }

    // Nothing for an event that the source has already.
    void add(Source& source, Subscription subscription)
    {
        if (std::none_of(source.subscriptions.cbegin(), source.subscriptions.cend(),
                         [&subscription](const Subscription& other) {
                             return other.event == subscription.event;
                         })) {
            subscription.order = ++m_lastOrder;
            source.subscriptions.push_back(std::move(subscription));
        }
    }

    // The list of the sources never changes, so a callback can hold one.
    void requestSchema(Source& source)
    {
        startRequest(AnswerMs, [this] {
            onServerHangs();
        });
        m_client.schema(source.target, [this, &source, request = m_lastRequest](const PhosphorIpc::IpcReply& reply) {
            if (!endRequest(request)) {
                return;
            }
            if (reply.isError()) {
                fail(source, reply);
            } else {
                subscribeFromSchema(source, reply.result.toObject());
            }
            sendNext();
        });
    }

    void subscribeFromSchema(Source& source, const QJsonObject& schema)
    {
        // Each event, once, with its query.
        QList<std::pair<QString, QString>> events;
        const QJsonArray entries = schema.value(QLatin1String("signals")).toArray();
        for (const QJsonValue& entry : entries) {
            const QString name = entry.toObject().value(QLatin1String("name")).toString();
            const std::pair event(name, entry.toObject().value(QLatin1String("query")).toString());
            if ((source.event == everyEvent() || source.event == name) && !events.contains(event)) {
                events.append(event);
            }
        }
        if (events.isEmpty()) {
            fail(source,
                 ownError(PhosphorIpc::ErrorCode::NoSuchSignal,
                          source.event == everyEvent()
                              ? QStringLiteral("target '%1' has no events").arg(source.target)
                              : QStringLiteral("target '%1' has no event '%2'").arg(source.target, source.event)));
            return;
        }
        if (m_words.initial && std::all_of(events.cbegin(), events.cend(), [](const auto& event) {
                return event.second.isEmpty();
            })) {
            fail(source,
                 ownError(PhosphorIpc::ErrorCode::NoSuchFn,
                          QStringLiteral("the schema names no query for '%1.%2', which --initial needs")
                              .arg(source.target, source.event)));
            return;
        }
        source.isComplete = true;
        const QJsonArray functions = schema.value(QLatin1String("functions")).toArray();
        for (const auto& [name, eventQuery] : std::as_const(events)) {
            const QString query = m_words.initial ? eventQuery : QString();
            int answerMs = AnswerMs;
            for (const QJsonValue& value : functions) {
                const QJsonObject function = value.toObject();
                if (!query.isEmpty() && function.value(QLatin1String("name")).toString() == query) {
                    answerMs = std::max(answerMs, function.value(QLatin1String("timeoutMs")).toInt());
                }
            }
            add(source, {.event = name, .query = query, .answerMs = answerMs});
        }
    }

    void subscribe(Source& source, Subscription& subscription)
    {
        const QString name = subscription.event;
        const QString query = subscription.query;
        startRequest(subscription.answerMs, [this, &source, name, query, answerMs = subscription.answerMs] {
            if (query.isEmpty()) {
                onServerHangs();
            } else {
                onLateQuery(source, name, answerMs);
            }
        });
        const auto onReply = [this, &source, request = m_lastRequest, name, query](const PhosphorIpc::IpcReply& reply) {
            if (!endRequest(request)) {
                return;
            }
            if (reply.isError()) {
                remove(source, name);
                fail(source, reply);
            } else if (!query.isEmpty()) {
                print(source.target, name, QStringLiteral("initial"), reply.result);
            }
            sendNext();
        };
        subscription.id = query.isEmpty() ? m_client.subscribe(source.target, name, onReply)
                                          : m_client.subscribeWithQuery(source.target, name, query, {}, onReply);
    }

    static void remove(Source& source, const QString& event)
    {
        std::erase_if(source.subscriptions, [&event](const Subscription& subscription) {
            return subscription.event == event;
        });
    }

    void onLateQuery(Source& source, const QString& event, int answerMs)
    {
        if (!m_words.reconnect) {
            finish(failWith(commandName(), noAnswer(answerMs), ExitTimeout));
            return;
        }
        for (const Subscription& subscription : source.subscriptions) {
            if (subscription.event == event) {
                m_client.unsubscribe(subscription.id);
            }
        }
        remove(source, event);
        source.isComplete = false;
        const QString message =
            QStringLiteral("no answer to the query of '%1.%2' (%3ms)").arg(source.target, event).arg(answerMs);
        if (isNew(message)) {
            // The program goes on, so the code does not matter.
            static_cast<void>(failWith(commandName(), message, ExitError));
        }
        m_checksServer = true;
        retry();
        sendNext();
    }

    void onEvent(qint64 id, const QString& target, const QString& name, const QJsonArray& args)
    {
        // A query can also send an event to its caller. It has no subscription,
        // so its ID is 0, as the one of a subscription that waits in the queue.
        const bool isSubscribed =
            id != 0 && std::any_of(m_sources.cbegin(), m_sources.cend(), [id](const Source& source) {
                return std::any_of(source.subscriptions.cbegin(), source.subscriptions.cend(),
                                   [id](const Subscription& subscription) {
                                       return subscription.id == id;
                                   });
            });
        if (m_code || !isSubscribed) {
            return;
        }
        print(target, name, QStringLiteral("args"), args);
        ++m_count;
        if (m_count == m_words.count) {
            finish(ExitSuccess);
        }
    }

    void print(const QString& target, const QString& name, const QString& member, const QJsonValue& value)
    {
        if (!printEvent({{QStringLiteral("target"), target}, {QStringLiteral("event"), name}, {member, value}},
                        m_output)
            && !m_code) {
            finish(failOutput(commandName()));
        }
    }

    // The server refused a request of the source, or ended a subscription. The
    // other subscriptions stay, so that their events are not lost.
    void fail(Source& source, const PhosphorIpc::IpcReply& error)
    {
        // closed() comes next, and tells about all of them.
        if (m_code
            || (error.fromClient && error.errorCode == QLatin1String(PhosphorIpc::ClientErrorCode::ConnectionClosed))) {
            return;
        }
        const QJsonObject frame{{QLatin1String(PhosphorIpc::Field::Code), error.errorCode},
                                {QLatin1String(PhosphorIpc::Field::Message), error.errorMessage},
                                {QLatin1String(PhosphorIpc::Field::Detail), error.errorDetail}};
        if (!m_words.reconnect) {
            finish(printServerError(commandName(), frame));
            return;
        }
        source.isComplete = false;
        if (isNew(error.errorCode + error.errorMessage)) {
            printServerError(commandName(), frame);
        }
        retry();
    }

    void onClosed(const QString& reason)
    {
        const QString ownReason = std::exchange(m_closeReason, {});
        if (m_code) {
            return;
        }
        for (Source& source : m_sources) {
            source.subscriptions.clear();
            source.isDue = false;
            source.isComplete = false;
        }
        m_isOpen = false;
        m_isWaiting = false;
        m_checksServer = false;
        m_limit.stop();
        const QString message = ownReason.isEmpty() ? reason : ownReason;
        if (!m_words.reconnect) {
            finish(failWith(commandName(), message, m_wasConnected ? ExitError : ExitNoConnection));
            return;
        }
        if (isNew(message)) {
            // The program goes on, so the code does not matter.
            static_cast<void>(failWith(commandName(), message, ExitError));
        }
        retry();
    }

    // Whether --reconnect did not print the problem yet, since the last time
    // that everything was subscribed.
    bool isNew(const QString& problem)
    {
        const bool isKnown = m_told.contains(problem);
        m_told.insert(problem);
        return !isKnown;
    }

    void retry()
    {
        if (!m_retry.isActive()) {
            m_retry.start(m_retryMs);
            m_retryMs = std::min(2 * m_retryMs, LastRetryMs);
        }
    }

    void onTimeout()
    {
        if (m_code) {
            return;
        }
        if (!m_wasReady) {
            finish(failWith(commandName(), QStringLiteral("not subscribed in time"), ExitTimeout));
        } else if (m_words.count > 0) {
            finish(failWith(commandName(),
                            QStringLiteral("%1 of %2 events came in time").arg(m_count).arg(m_words.count),
                            ExitTimeout));
        } else {
            finish(ExitSuccess);
        }
    }

    const SubscribeWords m_words;
    const QString m_socketPath;
    const Output m_output;
    std::vector<Source> m_sources;
    QEventLoop m_loop;
    QTimer m_retry;
    int m_retryMs = FirstRetryMs;
    int m_count = 0;
    // The time limit of the request that waits, and what happens at its end.
    QTimer m_limit;
    std::function<void()> m_onLate;
    int m_lastRequest = 0;
    int m_lastOrder = 0;
    bool m_isWaiting = false;
    // A query did not answer in its time. The next request tells whether the
    // server hangs.
    bool m_checksServer = false;
    // From connected() to closed().
    bool m_isOpen = false;
    // The last attempt made a connection.
    bool m_wasConnected = false;
    // Everything was subscribed at some time.
    bool m_wasReady = false;
    std::optional<int> m_code;
    // Why this program closed the connection itself.
    QString m_closeReason;
    QSet<QString> m_told;
    // The last member, so that it goes first: its callbacks use the others.
    PhosphorIpc::IpcClient m_client;
};

} // namespace

int runSubscribe(const QStringList& args, const QString& socketPath, const Output& output)
{
    QString error;
    const std::optional<SubscribeWords> words = parseSubscribeWords(args, &error);
    if (!words) {
        return failUsage(commandName(), error);
    }
    if (socketPath.isEmpty()) {
        return failWith(commandName(), QStringLiteral("no socket path (give --socket PATH)"), ExitNoConnection);
    }
    if (!installSignalHandlers()) {
        return failWith(commandName(), QStringLiteral("failed to install signal handlers (errno=%1)").arg(errno),
                        ExitError);
    }
    const auto teardown = qScopeGuard([] {
        teardownSignalHandlers(true, true);
    });

    Subscriber subscriber(*words, socketPath, output);
    // The server drops the subscriptions with the connection.
    QSocketNotifier signalNotifier(g_signalFd[0], QSocketNotifier::Read);
    QObject::connect(&signalNotifier, &QSocketNotifier::activated, &subscriber, [&subscriber, &signalNotifier] {
        signalNotifier.setEnabled(false);
        subscriber.onInterrupt();
    });
    return subscriber.run();
}

} // namespace PhosphorIpcCli
