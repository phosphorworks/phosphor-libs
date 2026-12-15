// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorMcpIpc/McpIpcManifest.h>

#include <PhosphorMcp/McpTool.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QSet>
#include <QStringView>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace PhosphorMcpIpc {

namespace {

// Larger than any manifest an application writes by hand, and small enough
// that a wrong path (a log, an image) is refused before it is read whole.
constexpr qint64 MaxManifestBytes = 4 * 1024 * 1024;

// Inline name set for duplicate checks. Stores up to 32 names on the stack and
// spills to QSet above 32 names.
template<typename NameType>
struct FlatNameSet
{
    static constexpr std::size_t kInlineCap = 32;
    std::array<NameType, kInlineCap> inlineNames{};
    std::size_t inlineCount = 0;
    bool spilled = false;
    QSet<NameType> overflow;

    [[nodiscard]] bool contains(const NameType& name) const
    {
        if (spilled) {
            return overflow.contains(name);
        }
        for (std::size_t i = 0; i < inlineCount; ++i) {
            if (inlineNames[i] == name) {
                return true;
            }
        }
        return false;
    }

    void insert(const NameType& name)
    {
        if (spilled) {
            overflow.insert(name);
            return;
        }
        if (inlineCount < kInlineCap) {
            inlineNames[inlineCount++] = name;
            return;
        }
        overflow.reserve(static_cast<qsizetype>(kInlineCap * 2));
        for (std::size_t i = 0; i < inlineCount; ++i) {
            overflow.insert(inlineNames[i]);
        }
        overflow.insert(name);
        spilled = true;
    }
};

QString errnoText(int error)
{
    return QString::fromStdString(std::generic_category().message(error));
}

// What is wrong with the values of one tool, or nothing. parse() and
// McpIpcManifest::problem() share it, so that a manifest from a file and
// one that code built have one set of rules.
QString toolProblem(const McpIpcManifestTool& tool)
{
    if (tool.target.isEmpty() || tool.method.isEmpty() || tool.method.contains(QLatin1Char('.'))) {
        return QStringLiteral("\"call\" is not of the form TARGET.METHOD");
    }
    if (!PhosphorMcp::McpTool::isValidName(tool.name)) {
        return QStringLiteral("\"name\" must be 1 to 128 of A-Z, a-z, 0-9, '_', '-' and '.'");
    }
    // The model reads only the description to choose a tool, so a tool
    // without one is a mistake of the manifest.
    if (tool.description.isEmpty()) {
        return QStringLiteral("\"description\" must not be empty");
    }
    if (tool.params) {
        const QStringList& params = *tool.params;
        const qsizetype count = params.size();
        if (count <= static_cast<qsizetype>(FlatNameSet<QStringView>::kInlineCap)) {
            for (qsizetype i = 0; i < count; ++i) {
                const QString& name = params.at(i);
                if (name.isEmpty()) {
                    return QStringLiteral("\"params\" holds an empty name");
                }
                for (qsizetype j = 0; j < i; ++j) {
                    if (params.at(j) == name) {
                        return QStringLiteral("\"params\" names \"%1\" twice").arg(name);
                    }
                }
            }
        } else {
            QSet<QStringView> seen;
            seen.reserve(count);
            for (qsizetype i = 0; i < count; ++i) {
                const QString& name = params.at(i);
                if (name.isEmpty()) {
                    return QStringLiteral("\"params\" holds an empty name");
                }
                const QStringView view(name);
                if (seen.contains(view)) {
                    return QStringLiteral("\"params\" names \"%1\" twice").arg(name);
                }
                seen.insert(view);
            }
        }
    }
    return {};
}

// Reads one optional boolean hint of "annotations".
bool readHintValue(const QJsonValue& value, QLatin1StringView key, std::optional<bool>* hint, QString* error)
{
    if (value.isUndefined()) {
        return true;
    }
    if (!value.isBool()) {
        *error = QStringLiteral("annotations.%1 is not a boolean").arg(key);
        return false;
    }
    *hint = value.toBool();
    return true;
}

bool readTool(const QJsonObject& object, McpIpcManifestTool* tool, QString* error)
{
    QJsonValue call(QJsonValue::Undefined);
    QJsonValue name(QJsonValue::Undefined);
    QJsonValue title(QJsonValue::Undefined);
    QJsonValue description(QJsonValue::Undefined);
    QJsonValue params(QJsonValue::Undefined);
    QJsonValue annotations(QJsonValue::Undefined);

    // Scan every member once to reject unknown keys and capture all known
    // fields without repeating binary searches on the object.
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        const QString key = it.key();
        if (key == QLatin1StringView("call")) {
            call = it.value();
        } else if (key == QLatin1StringView("name")) {
            name = it.value();
        } else if (key == QLatin1StringView("title")) {
            title = it.value();
        } else if (key == QLatin1StringView("description")) {
            description = it.value();
        } else if (key == QLatin1StringView("params")) {
            params = it.value();
        } else if (key == QLatin1StringView("annotations")) {
            annotations = it.value();
        } else {
            *error = QStringLiteral("unknown member \"%1\"").arg(key);
            return false;
        }
    }

    if (call.isUndefined()) {
        *error = QStringLiteral("there is no \"call\"");
        return false;
    }
    if (!call.isString()) {
        *error = QStringLiteral("\"call\" is not a string of the form TARGET.METHOD");
        return false;
    }
    const QString callText = call.toString();
    const qsizetype dot = callText.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot == callText.size() - 1) {
        *error = QStringLiteral("\"call\" is not a string of the form TARGET.METHOD");
        return false;
    }
    tool->target = callText.left(dot);
    tool->method = callText.mid(dot + 1);

    if (name.isUndefined()) {
        *error = QStringLiteral("there is no \"name\"");
        return false;
    }
    if (!name.isString()) {
        *error = QStringLiteral("\"name\" is not a string");
        return false;
    }
    tool->name = name.toString();

    if (!title.isUndefined()) {
        if (!title.isString()) {
            *error = QStringLiteral("\"title\" is not a string");
            return false;
        }
        QString titleText = title.toString();
        if (titleText.isEmpty()) {
            *error = QStringLiteral("\"title\" must not be empty");
            return false;
        }
        tool->title = std::move(titleText);
    }

    if (description.isUndefined()) {
        *error = QStringLiteral("there is no \"description\"");
        return false;
    }
    if (!description.isString()) {
        *error = QStringLiteral("\"description\" is not a string");
        return false;
    }
    tool->description = description.toString();

    if (!params.isUndefined()) {
        if (!params.isArray()) {
            *error = QStringLiteral("\"params\" is not an array");
            return false;
        }
        const QJsonArray entries = params.toArray();
        QStringList names;
        names.reserve(entries.size());
        for (const QJsonValue param : entries) {
            if (!param.isString()) {
                *error = QStringLiteral("\"params\" holds a value that is not a string");
                return false;
            }
            names.append(param.toString());
        }
        tool->params = std::move(names);
    }

    if (!annotations.isUndefined()) {
        if (!annotations.isObject()) {
            *error = QStringLiteral("\"annotations\" is not an object");
            return false;
        }
        QJsonValue readOnlyVal(QJsonValue::Undefined);
        QJsonValue destructiveVal(QJsonValue::Undefined);
        QJsonValue idempotentVal(QJsonValue::Undefined);
        QJsonValue openWorldVal(QJsonValue::Undefined);
        const QJsonObject hints = annotations.toObject();
        for (auto it = hints.constBegin(); it != hints.constEnd(); ++it) {
            const QString key = it.key();
            if (key == QLatin1StringView("readOnly")) {
                readOnlyVal = it.value();
            } else if (key == QLatin1StringView("destructive")) {
                destructiveVal = it.value();
            } else if (key == QLatin1StringView("idempotent")) {
                idempotentVal = it.value();
            } else if (key == QLatin1StringView("openWorld")) {
                openWorldVal = it.value();
            } else {
                *error = QStringLiteral("unknown member \"annotations.%1\"").arg(key);
                return false;
            }
        }
        if (!readHintValue(readOnlyVal, QLatin1StringView("readOnly"), &tool->readOnly, error)
            || !readHintValue(destructiveVal, QLatin1StringView("destructive"), &tool->destructive, error)
            || !readHintValue(idempotentVal, QLatin1StringView("idempotent"), &tool->idempotent, error)
            || !readHintValue(openWorldVal, QLatin1StringView("openWorld"), &tool->openWorld, error)) {
            return false;
        }
    }

    *error = toolProblem(*tool);
    return error->isEmpty();
}

} // namespace

QString McpIpcManifest::problem() const
{
    FlatNameSet<QStringView> names;
    for (qsizetype i = 0; i < tools.size(); ++i) {
        const McpIpcManifestTool& tool = tools.at(i);
        const QString reason = toolProblem(tool);
        if (!reason.isEmpty()) {
            return QStringLiteral("tools[%1]: %2").arg(QString::number(i), reason);
        }
        const QStringView nameView(tool.name);
        if (names.contains(nameView)) {
            return QStringLiteral("tools[%1]: another tool is named \"%2\"").arg(QString::number(i), tool.name);
        }
        names.insert(nameView);
    }
    return {};
}

std::optional<McpIpcManifest> McpIpcManifest::parse(const QByteArray& json, QString* error)
{
    const auto refuse = [&](const QString& message) -> std::optional<McpIpcManifest> {
        if (error) {
            *error = message;
        }
        return std::nullopt;
    };

    // QJsonValue reads any JSON text, where QJsonDocument takes only an
    // object or an array and would call a number at the root "not JSON".
    QJsonParseError parseError{};
    const QJsonValue value = QJsonValue::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        return refuse(QStringLiteral("not JSON at offset %1: %2")
                          .arg(QString::number(parseError.offset), parseError.errorString()));
    }
    if (!value.isObject()) {
        return refuse(QStringLiteral("the root is not an object"));
    }
    const QJsonObject root = value.toObject();
    QJsonValue tools(QJsonValue::Undefined);
    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (it.key() != QLatin1StringView("tools")) {
            return refuse(QStringLiteral("unknown member \"%1\" at the root").arg(it.key()));
        }
        tools = it.value();
    }
    if (tools.isUndefined()) {
        return refuse(QStringLiteral("the root has no \"tools\""));
    }
    if (!tools.isArray()) {
        return refuse(QStringLiteral("\"tools\" is not an array"));
    }

    McpIpcManifest manifest;
    FlatNameSet<QString> names;
    const QJsonArray entries = tools.toArray();
    manifest.tools.reserve(std::min<qsizetype>(entries.size(), 64));
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const QJsonValue entry = entries.at(i);
        if (!entry.isObject()) {
            return refuse(QStringLiteral("tools[%1] is not an object").arg(QString::number(i)));
        }
        McpIpcManifestTool tool;
        QString reason;
        if (!readTool(entry.toObject(), &tool, &reason)) {
            return refuse(QStringLiteral("tools[%1]: %2").arg(QString::number(i), reason));
        }
        if (names.contains(tool.name)) {
            return refuse(QStringLiteral("tools[%1]: another tool is named \"%2\"").arg(QString::number(i), tool.name));
        }
        names.insert(tool.name);
        manifest.tools.append(std::move(tool));
    }
    if (error) {
        error->clear();
    }
    return manifest;
}

std::optional<McpIpcManifest> McpIpcManifest::load(const QString& path, QString* error, bool* missing)
{
    if (missing) {
        *missing = false;
    }
    const auto refuse = [&](const QString& message) -> std::optional<McpIpcManifest> {
        if (error) {
            *error = message;
        }
        return std::nullopt;
    };
    if (path.isEmpty()) {
        return refuse(QStringLiteral("the path of the manifest is empty"));
    }

    // Without waiting: a plain open() of a FIFO waits for a writer, and
    // the server would never start. The flag changes nothing for a file.
    // O_NOCTTY, so that a terminal device at the path does not become the
    // terminal of this process before the check below refuses it.
    const QByteArray name = QFile::encodeName(path);
    const int descriptor = ::open(name.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (descriptor < 0) {
        const int openError = errno;
        if (openError == ENOENT) {
            // No file, or a link to no file. Only the first is "no manifest":
            // a link shows that someone meant a manifest to be here.
            struct stat link = {};
            if (::lstat(name.constData(), &link) != 0) {
                if (missing) {
                    *missing = true;
                }
                if (error) {
                    error->clear();
                }
                return McpIpcManifest();
            }
            return refuse(QStringLiteral("cannot read %1: it is a link to a file that does not exist").arg(path));
        }
        return refuse(QStringLiteral("cannot read %1: %2").arg(path, errnoText(openError)));
    }
    struct stat status = {};
    if (::fstat(descriptor, &status) != 0 || !S_ISREG(status.st_mode)) {
        ::close(descriptor);
        return refuse(QStringLiteral("%1 is not a regular file").arg(path));
    }
    QFile file;
    if (!file.open(descriptor, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(descriptor);
        return refuse(QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    const QByteArray json = file.read(MaxManifestBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        return refuse(QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    if (json.size() > MaxManifestBytes) {
        return refuse(QStringLiteral("%1 is larger than %2 bytes").arg(path, QString::number(MaxManifestBytes)));
    }
    QString reason;
    std::optional<McpIpcManifest> manifest = parse(json, &reason);
    if (!manifest) {
        return refuse(QStringLiteral("%1: %2").arg(path, reason));
    }
    if (error) {
        error->clear();
    }
    return manifest;
}

} // namespace PhosphorMcpIpc
