// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcSchemaFile.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLatin1String>
#include <QMap>
#include <QSaveFile>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace PhosphorIpc::IpcSchemaFile {

namespace {

QString targetOf(const QJsonObject& schema)
{
    return schema.value(QLatin1String("target")).toString();
}

} // namespace

QByteArray content(QList<QJsonObject> schemas)
{
    std::ranges::stable_sort(schemas, {}, targetOf);
    QJsonArray list;
    for (const QJsonObject& schema : std::as_const(schemas)) {
        list.append(schema);
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("schemas"), list}}).toJson(QJsonDocument::Indented);
}

std::expected<void, QString> write(const QString& path, const QList<QJsonObject>& schemas)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content(schemas)) < 0 || !file.commit()) {
        return std::unexpected(QStringLiteral("cannot write %1: %2").arg(path, file.errorString()));
    }
    return {};
}

std::expected<void, QString> check(const QString& path, const QList<QJsonObject>& schemas)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    const QByteArray bytes = file.readAll();
    if (bytes == content(schemas)) {
        return {};
    }
    QMap<QString, QJsonObject> old;
    const QJsonArray list = QJsonDocument::fromJson(bytes).object().value(QLatin1String("schemas")).toArray();
    for (const QJsonValue& value : list) {
        old.insert(targetOf(value.toObject()), value.toObject());
    }
    QStringList names;
    for (const QJsonObject& schema : schemas) {
        const QString name = targetOf(schema);
        if (old.take(name) != schema) {
            names.append(name);
        }
    }
    names.append(old.keys());
    names.sort();
    return std::unexpected(
        names.isEmpty()
            ? QStringLiteral("%1 has the same schemas in another form").arg(path)
            : QStringLiteral("%1 differs from the program in: %2").arg(path, names.join(QLatin1String(", "))));
}

} // namespace PhosphorIpc::IpcSchemaFile
