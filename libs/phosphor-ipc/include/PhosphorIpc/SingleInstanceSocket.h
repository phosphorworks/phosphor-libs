// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/phosphoripccore_export.h>

#include <QObject>
#include <QString>
#include <QStringList>
#include <QtCore/qtclasshelpermacros.h>

#include <memory>

namespace PhosphorIpc {

// Makes one process the only instance of a program, and gives it the
// arguments of each later start.
//
//     using Result = PhosphorIpc::SingleInstanceSocket::Result;
//     PhosphorIpc::SingleInstanceSocket instance(path);
//     Result result = instance.acquire();
//     if (result == Result::Secondary) {
//         if (instance.activate(app.arguments(), token))
//             return 0;
//         result = instance.acquire(5000); // the other process can be at its end
//     }
//     if (result != Result::Primary)
//         return 1;
//
//   - The instance is the process that holds a lock on `<socket>.lock`. The
//     kernel lets one process have it, so two programs that start together
//     never both become the instance. The file stays, and nothing may
//     remove it: with a new file, a second process gets a second lock.
//   - The process holds the lock until it exits, also after this object
//     went. So a successor starts after the last save of the old process.
//     A child that a fork() without exec() makes holds it too.
//   - The socket is not the one of the program's IpcRouter. Give it a name
//     of its own, and start the IpcRouter after acquire() gave Primary.
//     Then no second starter can take the path of the router.
//   - Make one object for a path in a process, and keep it. A second one gets
//     Secondary, because the process holds the lock already.
//   - acquire() and activate() wait, as they run before the event loop. The
//     QCoreApplication must exist already.
class PHOSPHORIPCCORE_EXPORT SingleInstanceSocket : public QObject
{
    Q_OBJECT
public:
    enum class Result {
        // This process is the instance.
        Primary,
        // Another process is.
        Secondary,
        // The lock file or the socket cannot be made, the path is not
        // absolute, or there is no QCoreApplication. A warning tells which.
        // This process does not hold the lock.
        Error,
    };
    Q_ENUM(Result)

    // An absolute path in a directory that exists.
    explicit SingleInstanceSocket(const QString& socketPath, QObject* parent = nullptr);
    ~SingleInstanceSocket() override;
    Q_DISABLE_COPY_MOVE(SingleInstanceSocket)

    // Tries to become the instance. Waits up to `waitMs` for the process
    // that is, for a program that replaces it.
    [[nodiscard]] Result acquire(int waitMs = 0);

    // Tells the instance about this start. `activationToken` is the token of
    // xdg-activation, or empty. True when the instance has both. It waits
    // up to 2 seconds, as the instance can still be at its start. False
    // tells only that the instance did not confirm it. The instance can be at
    // its end, or run as another user. Or its event loop does not run, and it
    // can still get the start later. Only acquire() with a time tells whether
    // it is gone. A request over 1 MiB is refused too.
    [[nodiscard]] bool activate(const QStringList& arguments, const QString& activationToken);

Q_SIGNALS:
    // Another process called activate(). Only in the instance, and from the
    // event loop. Connect to it before anything runs an event loop after
    // acquire(): a start without a receiver is lost. No access check runs
    // before it (IpcRouter::setAccessCheck). A slot that must not act while
    // the session is locked checks the lock itself.
    void activated(const QStringList& arguments, const QString& activationToken);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorIpc
