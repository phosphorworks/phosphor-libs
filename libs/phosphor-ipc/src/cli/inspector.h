// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "client.h"

#include <QDeadlineTimer>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace PhosphorIpcCli {

// Asks a server for its targets and their schemas, on one connection. It
// calls no function. It connects for the first request.
class Inspector
{
public:
    // No request goes on after `deadline`.
    explicit Inspector(const QString& socketPath, QDeadlineTimer deadline = QDeadlineTimer(QDeadlineTimer::Forever));

    // The names of the targets, sorted. Nothing on a failure.
    [[nodiscard]] std::optional<QStringList> targets();
    // The schema of a target. Nothing on a failure.
    [[nodiscard]] std::optional<QJsonObject> schema(const QString& target);

    // Whether the last failure is that the server has no such target.
    [[nodiscard]] bool isTargetMissing() const;
    // Tells the last failure on stderr, and returns the exit code.
    [[nodiscard]] int fail(const QString& command) const;

private:
    [[nodiscard]] std::optional<QJsonValue> request(QJsonObject request);

    const QString m_socketPath;
    const QDeadlineTimer m_deadline;
    Client m_client;
    int m_lastId = 0;
    // The last failure: an error frame, a broken answer, or one of m_client.
    QJsonObject m_errorFrame;
    QString m_protocolError;
};

} // namespace PhosphorIpcCli
