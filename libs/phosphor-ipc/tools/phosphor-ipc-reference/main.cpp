// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Build-time generator for the pages of a program of PhosphorIpcCli:
//
//   phosphor-ipc-reference markdown|man PROGRAM.json SCHEMAS.json
//       [--output FILE | --check FILE]
//
// PROGRAM.json describes the program (README.md), and SCHEMAS.json is an
// IpcSchemaFile. The page goes to stdout without an option. --check writes
// nothing, and fails when FILE is not the page.
//
// Exit codes: 0 success, 1 the page of --check differs or a file is wrong,
// 2 wrong usage. It links QtCore alone, and needs no display, no server and no
// Qt plugin.

#include "reference.h"

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLatin1String>
#include <QSaveFile>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <cstdio>
#include <expected>
#include <optional>

namespace {

using namespace PhosphorIpcCli;

constexpr int ExitProblem = 1;
constexpr int ExitWrongUsage = 2;

int fail(const QString& message)
{
    QTextStream(stderr) << "phosphor-ipc-reference: " << message << "\n";
    return ExitProblem;
}

int failArguments()
{
    QTextStream(stderr) << "usage: phosphor-ipc-reference markdown|man PROGRAM.json SCHEMAS.json "
                           "[--output FILE | --check FILE]\n";
    return ExitWrongUsage;
}

std::expected<QByteArray, QString> readFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    return file.readAll();
}

std::expected<QJsonObject, QString> readObject(const QString& path)
{
    const std::expected<QByteArray, QString> bytes = readFile(path);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    QJsonParseError error;
    const QJsonDocument json = QJsonDocument::fromJson(*bytes, &error);
    if (error.error != QJsonParseError::NoError) {
        return std::unexpected(QStringLiteral("%1: %2 at byte %3").arg(path, error.errorString()).arg(error.offset));
    }
    if (!json.isObject()) {
        return std::unexpected(QStringLiteral("%1 is no JSON object").arg(path));
    }
    return json.object();
}

int check(const QString& path, const QByteArray& page)
{
    const std::expected<QByteArray, QString> old = readFile(path);
    if (!old) {
        return fail(old.error());
    }
    if (*old == page) {
        return 0;
    }
    const QList<QByteArray> oldLines = old->split('\n');
    const QList<QByteArray> newLines = page.split('\n');
    qsizetype line = 0;
    while (line < oldLines.size() && line < newLines.size() && oldLines.at(line) == newLines.at(line)) {
        ++line;
    }
    return fail(
        QStringLiteral("%1 is not the page of these files. Write it again with --output. The first difference is in "
                       "line %2:\n- %3\n+ %4")
            .arg(path)
            .arg(line + 1)
            .arg(QString::fromUtf8(oldLines.value(line)), QString::fromUtf8(newLines.value(line))));
}

} // namespace

int main(int argc, char** argv)
{
    QStringList words;
    for (int i = 1; i < argc; ++i) {
        words.append(QString::fromLocal8Bit(argv[i]));
    }
    if (words.size() != 3 && words.size() != 5) {
        return failArguments();
    }
    std::optional<PageFormat> format;
    if (words.at(0) == QLatin1String("markdown")) {
        format = PageFormat::Markdown;
    } else if (words.at(0) == QLatin1String("man")) {
        format = PageFormat::Man;
    }
    const QString option = words.value(3);
    const bool isCheck = option == QLatin1String("--check");
    if (!format || (words.size() == 5 && !isCheck && option != QLatin1String("--output"))) {
        return failArguments();
    }

    const std::expected<QJsonObject, QString> program = readObject(words.at(1));
    if (!program) {
        return fail(program.error());
    }
    const std::expected<QJsonObject, QString> schemas = readObject(words.at(2));
    if (!schemas) {
        return fail(schemas.error());
    }
    const std::expected<QString, QString> page = referencePage(*program, *schemas, *format);
    if (!page) {
        return fail(page.error());
    }
    const QByteArray bytes = page->toUtf8();
    const QString path = words.value(4);
    if (isCheck) {
        return check(path, bytes);
    }
    if (words.size() == 3) {
        const bool isWritten = std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout) == size_t(bytes.size())
            && std::fflush(stdout) == 0;
        return isWritten ? 0 : fail(QStringLiteral("cannot write the page to stdout"));
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        return fail(QStringLiteral("cannot write %1: %2").arg(path, file.errorString()));
    }
    return 0;
}
