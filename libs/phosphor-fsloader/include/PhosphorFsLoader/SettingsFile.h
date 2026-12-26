// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorFsLoader/phosphorfsloader_export.h>

#include <QtCore/QByteArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <expected>

namespace PhosphorFsLoader {

/// Why a program cannot read a settings file.
struct SettingsFileMistake
{
    /// The line of the mistake, from 1. It is 0 when the mistake has no line, as in an empty file.
    int line = 0;
    /// The translated reason, without a capital letter and without a period: "a comma is missing".
    QString reason;

    bool operator==(const SettingsFileMistake&) const = default;
};

/// What the program uses in place of the faulty part.
enum class SettingsFallback : unsigned char {
    /// The settings from before the change of the file.
    Current,
    /// The defaults, because the program starts and has no settings from before.
    Defaults,
    /// Nothing. The program leaves the faulty entry of a list out, because it has no version from before and no
    /// default. It has a text only for wrong values.
    LeftOut,
};

/**
 * @brief Read the JSON object of a settings file.
 *
 * The JSON reader of Qt decides if the text is good. Its error gives no usable reason: a missing comma, a comment and
 * a name without quotation marks are all an "unterminated object". Thus a scan of the text finds the first mistake.
 */
[[nodiscard]] PHOSPHORFSLOADER_EXPORT std::expected<QJsonObject, SettingsFileMistake>
parseSettings(const QByteArray& text);

/// Open the file at @p path and give its bytes to `parseSettings()`. A file that does not exist is a mistake here.
/// Check for it first when it means the defaults.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT std::expected<QJsonObject, SettingsFileMistake>
readSettingsFile(const QString& path);

/// The title of a message about a faulty settings file.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT QString settingsFileMessageTitle();

/// The text of a message about a file that cannot be read:
/// "appearance.json, line 12: a comma is missing. Keeping the current settings."
/// It holds only the name of the file. Put the full path into the log.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT QString settingsFileMessage(const QString& path,
                                                                  const SettingsFileMistake& mistake,
                                                                  SettingsFallback fallback);

/// The text of a message about wrong values in a file that can be read:
/// "appearance.json: gap must be a whole number from 0 to 200. Keeping the current value."
/// For several wrong values, it gives the first reason and the number of the others:
/// "appearance.json: edge must be one of: top, bottom. 2 more mistakes. Keeping the current values."
/// @p reasons holds one reason for each wrong value, without a period. The text is empty when @p reasons is empty.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT QString settingsFileMessage(const QString& path, const QStringList& reasons,
                                                                  SettingsFallback fallback);

} // namespace PhosphorFsLoader
