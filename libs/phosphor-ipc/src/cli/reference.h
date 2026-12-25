// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonObject>
#include <QString>

#include <expected>

namespace PhosphorIpcCli {

enum class PageFormat {
    // The reference page in the documents of a repository.
    Markdown,
    // The man page, for `man`.
    Man,
};

// The page of a program, or the reason that there is none. `program` describes
// the program, and `schemas` is the content of an IpcSchemaFile. The README of
// phosphor-ipc has the members of `program`. An unknown member is an error.
//
// The same objects give the same page, with no date, no version and no path. The
// text about the client itself, such as its options, comes from this library.
[[nodiscard]] std::expected<QString, QString> referencePage(const QJsonObject& program, const QJsonObject& schemas,
                                                            PageFormat format);

} // namespace PhosphorIpcCli
