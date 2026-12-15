// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/AppProfile.h>
#include <PhosphorPackages/LockFile.h>
#include <PhosphorPackages/TreeHash.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <utility>

namespace PhosphorPackages {

namespace {
constexpr qint64 MaxLockBytes = 4 * 1024 * 1024;

bool hex(const QString& text, int length) noexcept
{
    if (length <= 0 || text.size() != length)
        return false;
    const QChar* data = text.constData();
    for (qsizetype i = 0; i < length; ++i) {
        const char16_t ch = data[i].unicode();
        if (!((ch >= u'0' && ch <= u'9') || (ch >= u'a' && ch <= u'f')))
            return false;
    }
    return true;
}

QString readEntries(const QJsonValue& value, QMap<QString, LockEntry>& out)
{
    if (!value.isObject())
        return QStringLiteral("packages must be an object");
    const QJsonObject entries = value.toObject();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const QJsonObject fields = it.value().toObject();
        LockEntry entry;
        entry.id = it.key();
        const auto bad = [&](const char* field) {
            return QStringLiteral("the entry %1 has no valid %2").arg(entry.id.left(64), QLatin1String(field));
        };
        if (!isPackageId(entry.id) || !it.value().isObject())
            return QStringLiteral("the entry %1 is not a package").arg(entry.id.left(64));
        const auto version = Version::parse(fields.value(QLatin1String("version")).toString());
        if (!version)
            return bad("version");
        entry.version = *version;
        const QString kind = fields.value(QLatin1String("kind")).toString();
        if (kind == QLatin1String("library"))
            entry.kind = Manifest::Kind::Library;
        else if (kind == QLatin1String("package"))
            entry.kind = Manifest::Kind::Package;
        else
            return bad("kind");
        entry.source = fields.value(QLatin1String("source")).toString();
        if (entry.source.isEmpty())
            return bad("source");
        entry.commit = fields.value(QLatin1String("commit")).toString();
        if (!entry.commit.isEmpty() && !hex(entry.commit, 40) && !hex(entry.commit, 64))
            return bad("commit");
        entry.archiveSha256 = fields.value(QLatin1String("archiveSha256")).toString();
        if (!entry.archiveSha256.isEmpty() && !hex(entry.archiveSha256, 64))
            return bad("archiveSha256");
        if (entry.commit.isEmpty() == entry.archiveSha256.isEmpty())
            return QStringLiteral("the entry %1 needs either a commit or an archiveSha256").arg(entry.id);
        entry.tree = fields.value(QLatin1String("tree")).toString();
        if (!isTreeHash(entry.tree))
            return bad("tree");
        entry.range = fields.value(QLatin1String("range")).toString();
        if (!entry.range.isEmpty() && !VersionRange::parse(entry.range))
            return bad("range");
        const QJsonValue requiredBy = fields.value(QLatin1String("requiredBy"));
        if (!requiredBy.isUndefined() && !requiredBy.isArray())
            return bad("requiredBy");
        for (const QJsonValue& by : requiredBy.toArray()) {
            if (!isPackageId(by.toString()))
                return bad("requiredBy");
            entry.requiredBy.append(by.toString());
        }
        // The name of an index. The `"index": true` of an earlier format
        // names no index, and is refused.
        const QJsonValue index = fields.value(QLatin1String("index"));
        if (!index.isUndefined() && !(index.isString() && isIndexName(index.toString())))
            return bad("index");
        entry.index = index.toString();
        out.insert(entry.id, entry);
    }
    return {};
}

QJsonObject writeEntries(const QMap<QString, LockEntry>& entries)
{
    QJsonObject out;
    for (const LockEntry& entry : entries) {
        QJsonObject fields{
            {QStringLiteral("version"), entry.version.toString()},
            {QStringLiteral("kind"), Manifest::kindName(entry.kind)},
            {QStringLiteral("source"), entry.source},
            {QStringLiteral("tree"), entry.tree},
        };
        if (!entry.commit.isEmpty())
            fields.insert(QStringLiteral("commit"), entry.commit);
        if (!entry.archiveSha256.isEmpty())
            fields.insert(QStringLiteral("archiveSha256"), entry.archiveSha256);
        if (!entry.range.isEmpty())
            fields.insert(QStringLiteral("range"), entry.range);
        if (!entry.requiredBy.isEmpty())
            fields.insert(QStringLiteral("requiredBy"), QJsonArray::fromStringList(entry.requiredBy));
        if (!entry.index.isEmpty())
            fields.insert(QStringLiteral("index"), entry.index);
        out.insert(entry.id, fields);
    }
    return out;
}
} // namespace

QString Lock::read(const QString& path, Lock& result)
{
    // Into a lock of its own: a file that fails half way gives no entries.
    result = {};
    Lock out;
    QFile file(path);
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly))
        return QStringLiteral("cannot read %1").arg(path);
    const QByteArray bytes = file.read(MaxLockBytes + 1);
    if (bytes.size() > MaxLockBytes)
        return QStringLiteral("%1 is larger than 4 MiB").arg(path);
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return QStringLiteral("%1 is not a JSON object").arg(path);
    const QJsonObject root = document.object();
    if (root.value(QLatin1String("lockVersion")) != QJsonValue(FormatVersion))
        return QStringLiteral("%1 has lockVersion %2, and this version reads %3")
            .arg(path)
            .arg(root.value(QLatin1String("lockVersion")).toInt())
            .arg(FormatVersion);
    if (const QString why = readEntries(root.value(QLatin1String("packages")), out.packages); !why.isEmpty())
        return QStringLiteral("%1: %2").arg(path, why);
    const QJsonValue previous = root.value(QLatin1String("previous"));
    if (!previous.isUndefined()) {
        out.hasPrevious = true;
        if (const QString why = readEntries(previous, out.previous); !why.isEmpty())
            return QStringLiteral("%1: previous: %2").arg(path, why);
    }
    result = std::move(out);
    return {};
}

QString Lock::write(const QString& path) const
{
    QJsonObject root{
        {QStringLiteral("lockVersion"), FormatVersion},
        {QStringLiteral("packages"), writeEntries(packages)},
    };
    if (hasPrevious)
        root.insert(QStringLiteral("previous"), writeEntries(previous));
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return QStringLiteral("cannot write %1").arg(path);
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit())
        return QStringLiteral("cannot write %1").arg(path);
    return {};
}

} // namespace PhosphorPackages
