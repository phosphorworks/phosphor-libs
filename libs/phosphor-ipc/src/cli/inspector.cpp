// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "inspector.h"

#include "subcommands.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QJsonArray>
#include <QJsonValue>
#include <QLatin1String>
#include <QTextStream>

#include <algorithm>

namespace PhosphorIpcCli {

namespace {
// How long one request waits for its answer.
constexpr int RequestTimeoutMs = 2000;
} // namespace

Inspector::Inspector(const QString& socketPath, QDeadlineTimer deadline)
    : m_socketPath(socketPath)
    , m_deadline(deadline)
{
}

std::optional<QJsonValue> Inspector::request(QJsonObject request)
{
    m_errorFrame = {};
    m_protocolError.clear();
    // Never 0, which waits without a limit.
    const auto limitMs = [this] {
        return m_deadline.isForever()
            ? RequestTimeoutMs
            : static_cast<int>(std::clamp<qint64>(m_deadline.remainingTime(), 1, RequestTimeoutMs));
    };
    if (!m_client.isConnected() && !m_client.connectTo(m_socketPath, limitMs())) {
        return std::nullopt;
    }
    request.insert(QLatin1String(PhosphorIpc::Field::Id), ++m_lastId);
    const std::optional<QJsonObject> response = m_client.request(request, limitMs());
    if (!response) {
        return std::nullopt;
    }
    if (isErrorFrame(*response)) {
        m_errorFrame = *response;
        return std::nullopt;
    }
    return response->value(QLatin1String(PhosphorIpc::Field::Result));
}

std::optional<QStringList> Inspector::targets()
{
    const std::optional<QJsonValue> result =
        request({{QLatin1String(PhosphorIpc::Field::Type), QLatin1String(PhosphorIpc::RequestType::List)}});
    if (!result) {
        return std::nullopt;
    }
    QStringList names;
    const QJsonArray entries = result->toArray();
    for (const QJsonValue& entry : entries) {
        if (!entry.isString()) {
            // Server contract is string[]; non-string entries are a
            // protocol violation, log to stderr but keep going so a
            // partial list still surfaces.
            QTextStream(stderr) << programName() << " list: ignoring non-string entry in result array\n";
            continue;
        }
        names.append(entry.toString());
    }
    // Stable output regardless of QHash insertion order.
    names.sort();
    return names;
}

std::optional<QJsonObject> Inspector::schema(const QString& target)
{
    const std::optional<QJsonValue> result =
        request({{QLatin1String(PhosphorIpc::Field::Type), QLatin1String(PhosphorIpc::RequestType::Schema)},
                 {QLatin1String(PhosphorIpc::Field::Target), target}});
    if (!result) {
        return std::nullopt;
    }
    if (!result->isObject()) {
        // Defensive: server contract is `result` is the schema
        // object. A non-object result is a protocol violation that
        // would otherwise pretty-print as `{}` with exit 0,
        // silently misleading.
        m_protocolError = QStringLiteral("protocol error: server returned non-object result");
        return std::nullopt;
    }
    return result->toObject();
}

bool Inspector::isTargetMissing() const
{
    return m_errorFrame.value(QLatin1String(PhosphorIpc::Field::Code)).toString()
        == QLatin1String(PhosphorIpc::ErrorCode::NoSuchTarget);
}

int Inspector::fail(const QString& command) const
{
    if (!m_errorFrame.isEmpty()) {
        return printServerError(command, m_errorFrame);
    }
    return m_protocolError.isEmpty() ? failClient(command, m_client) : failWith(command, m_protocolError, ExitError);
}

} // namespace PhosphorIpcCli
