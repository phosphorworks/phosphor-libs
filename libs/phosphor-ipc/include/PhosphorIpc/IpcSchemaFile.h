// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/phosphoripccore_export.h>

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <expected>

// The schemas of all targets of a program in one file of its repository. The
// build tool phosphor-ipc-reference makes the reference page and the man page
// from it, so a build needs no running program.
//
// A test of the program registers its targets, writes the file on request and
// compares it in each other run:
//
//   QList<QJsonObject> schemas;
//   for (const QString& target : router.listTargets())
//       schemas.append(router.schemaFor(target));
//   const auto same = PhosphorIpc::IpcSchemaFile::check(path, schemas);
//   QVERIFY2(same, qPrintable(same.error_or(QString())));
namespace PhosphorIpc::IpcSchemaFile {

// The bytes of the file: {"schemas": [...]}, with one schema of
// IpcRouter::schemaFor() for each target, in the order of the target names.
// The same schemas give the same bytes, in any order.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QByteArray content(QList<QJsonObject> schemas);

// Writes the file, or tells why it cannot.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT std::expected<void, QString> write(const QString& path,
                                                                        const QList<QJsonObject>& schemas);

// Whether the file has these schemas. If not, the reason names each target
// that is different, new or gone.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT std::expected<void, QString> check(const QString& path,
                                                                        const QList<QJsonObject>& schemas);

} // namespace PhosphorIpc::IpcSchemaFile
