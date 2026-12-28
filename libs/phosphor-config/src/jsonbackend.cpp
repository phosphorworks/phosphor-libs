// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/IGroupPathResolver.h>
#include <PhosphorConfig/JsonBackend.h>
#include <PhosphorConfig/MigrationRunner.h>
#include <PhosphorConfig/Schema.h>

#include <PhosphorFsLoader/FileLock.h>

#include <QColor>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHashFunctions>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLatin1String>
#include <QList>
#include <QSaveFile>
#include <QSet>
#include <QStringList>
#include <QStringView>
#include <QTimer>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <optional>
#include <vector>

namespace PhosphorConfig {

namespace {

/// Maximum nesting depth for recursive JSON traversal. Guards against stack
/// overflow from pathologically deep dot paths or malicious configs.
constexpr int MaxDotPathDepth = 8;

/// Maximum unique warn-once entries to retain per backend instance. A
/// long-running daemon processing many distinct keys would otherwise grow
/// the set unboundedly. Once the cap is hit further unique warnings are
/// emitted but not deduped; the alternative (silencing them) would hide
/// real corruption.
constexpr int MaxWarnOnceEntries = 1024;

/// Split a dot-path group name into stack QStringView segments with depth enforcement.
/// Returns 0 if the group name resolves to no segments or exceeds MaxDotPathDepth.
int splitDotPathViews(QStringView groupName, std::array<QStringView, MaxDotPathDepth>& out, const char* caller)
{
    if (groupName.isEmpty()) {
        qWarning("PhosphorConfig::JsonBackend (%s): empty group name", caller);
        return 0;
    }
    const qsizetype firstDot = groupName.indexOf(QLatin1Char('.'));
    if (firstDot < 0) {
        out[0] = groupName;
        return 1;
    }

    int count = 0;
    qsizetype pos = 0;
    const qsizetype len = groupName.size();
    while (pos < len) {
        qsizetype nextDot = groupName.indexOf(QLatin1Char('.'), pos);
        if (nextDot < 0) {
            nextDot = len;
        }
        const QStringView seg = groupName.sliced(pos, nextDot - pos);
        if (!seg.isEmpty()) {
            if (count >= MaxDotPathDepth) {
                int totalSegments = count + 1;
                qsizetype scan = nextDot + 1;
                while (scan < len) {
                    qsizetype d = groupName.indexOf(QLatin1Char('.'), scan);
                    if (d < 0) {
                        d = len;
                    }
                    if (d > scan) {
                        ++totalSegments;
                    }
                    scan = d + 1;
                }
                qWarning(
                    "PhosphorConfig::JsonBackend (%s): group '%s' exceeds MaxDotPathDepth (%d segments, max %d) — "
                    "rejecting",
                    caller, qPrintable(groupName.toString()), totalSegments, MaxDotPathDepth);
                return 0;
            }
            out[static_cast<size_t>(count++)] = seg;
        }
        pos = nextDot + 1;
    }
    if (count == 0) {
        qWarning("PhosphorConfig::JsonBackend (%s): group '%s' resolved to no segments", caller,
                 qPrintable(groupName.toString()));
    }
    return count;
}

/// Split a dot-path group name into segments with depth enforcement.
/// Returns empty list if the group name resolves to no segments, or if it
/// exceeds @c MaxDotPathDepth.
QStringList splitDotPath(const QString& groupName, const char* caller)
{
    std::array<QStringView, MaxDotPathDepth> views;
    const int count = splitDotPathViews(groupName, views, caller);
    QStringList segments;
    segments.reserve(count);
    for (int i = 0; i < count; ++i) {
        segments.append(views[static_cast<size_t>(i)].toString());
    }
    return segments;
}

/// Navigate a path of QStringView segments without heap allocations.
QJsonObject navigatePathViews(const QJsonObject& root, const QStringView* segments, int count)
{
    if (count <= 0) {
        return {};
    }
    QJsonObject current = root;
    for (int i = 0; i < count; ++i) {
        const auto it = current.constFind(segments[i]);
        if (it == current.constEnd() || !it->isObject()) {
            return {};
        }
        current = it->toObject();
    }
    return current;
}

/// Build a chain of existing JSON objects along the given path.
/// chain[i] is the object found at segments[i] within the previous level;
/// absent nodes yield empty objects.
QList<QJsonObject> buildDotPathChain(const QJsonObject& root, const QStringList& segments)
{
    QList<QJsonObject> chain;
    chain.reserve(segments.size());
    for (int i = 0; i < segments.size(); ++i) {
        const QJsonObject& parent = (i == 0) ? root : chain[i - 1];
        chain.append(parent.value(segments[i]).toObject());
    }
    return chain;
}

QJsonObject navigatePath(const QJsonObject& root, const QStringList& segments)
{
    if (segments.isEmpty()) {
        return {};
    }
    QJsonObject current = root;
    for (const QString& seg : segments) {
        const auto it = current.constFind(seg);
        if (it == current.constEnd() || !it->isObject()) {
            return {};
        }
        current = it->toObject();
    }
    return current;
}

/// Write @p leaf into @p root along the segmented path using stack storage.
bool writeAtPathViews(QJsonObject& root, const QStringView* segments, int count, const QJsonObject& leaf)
{
    if (count <= 0 || count > MaxDotPathDepth) {
        return false;
    }
    std::array<QJsonObject, MaxDotPathDepth> chain;
    for (int i = 0; i < count; ++i) {
        const QJsonObject& parent = (i == 0) ? root : chain[static_cast<size_t>(i - 1)];
        chain[static_cast<size_t>(i)] = parent.value(segments[i]).toObject();
    }
    if (chain[static_cast<size_t>(count - 1)] == leaf) {
        return false;
    }
    QJsonObject current = leaf;
    for (int i = count - 1; i >= 1; --i) {
        QJsonObject parent = chain[static_cast<size_t>(i - 1)];
        parent.insert(segments[i], current);
        current = parent;
    }
    root.insert(segments[0], current);
    return true;
}

/// Write @p leaf into @p root along the segmented path. Takes a pre-built
/// chain of intermediate objects so the caller's equality-skip check (which
/// already walked the path) doesn't pay for a second traversal.
void writeAtPathWithChain(QJsonObject& root, const QStringList& segments, const QList<QJsonObject>& chain,
                          const QJsonObject& leaf)
{
    if (segments.isEmpty()) {
        return;
    }
    QJsonObject current = leaf;
    for (int i = segments.size() - 1; i >= 1; --i) {
        QJsonObject parent = chain[i - 1];
        parent[segments[i]] = current;
        current = parent;
    }
    root[segments[0]] = current;
}

/// Coerce @p val to the string form the backend's string readers return.
/// Arrays / objects come back as compact JSON so callers that round-trip
/// complex values (trigger lists etc.) via strings keep working; bools and
/// numbers get their canonical text. Shared by @c JsonGroup::readString and
/// @c JsonBackend::readRootString so the two cannot drift: the same value
/// under a group key and under a root key must read back the same way.
QString jsonValueToString(const QJsonValue& val, const QString& defaultValue)
{
    if (val.isArray()) {
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    }
    if (val.isObject()) {
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    }
    if (val.isBool()) {
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    }
    if (val.isDouble()) {
        return QString::number(val.toDouble(), 'g', 17);
    }
    return val.toString(defaultValue);
}

/// @p over laid onto @p base: objects merge key by key at every depth, and
/// any other value in @p over replaces whatever @p base holds there. This is
/// the one definition of what an overlay means; the group-level lookup below
/// and the enumeration in @c groupList both reduce to it.
QJsonObject mergedOver(QJsonObject base, const QJsonObject& over)
{
    for (auto it = over.constBegin(); it != over.constEnd(); ++it) {
        const QJsonValue existing = base.value(it.key());
        if (it.value().isObject() && existing.isObject()) {
            base.insert(it.key(), mergedOver(existing.toObject(), it.value().toObject()));
        } else {
            base.insert(it.key(), it.value());
        }
    }
    return base;
}

/// The object at @p segments in `mergedOver(root, overlay)`, computed without
/// merging the whole document on every read. Walks both trees in step: while
/// the overlay has objects along the path the two merge at the leaf; where the
/// overlay has nothing the file's object is returned untouched; and a non-object
/// overlay value along the path replaces the group, exactly as the full merge
/// would, so the group reads as empty.
QJsonObject overlaidGroupObjectViews(const QJsonObject& root, const QJsonObject& overlay, const QStringView* segments,
                                     int count)
{
    if (count <= 0) {
        return {};
    }
    if (overlay.isEmpty()) {
        return navigatePathViews(root, segments, count);
    }
    QJsonObject file = root;
    QJsonObject over = overlay;
    for (int i = 0; i < count; ++i) {
        const auto overIt = over.constFind(segments[i]);
        if (overIt == over.constEnd()) {
            return navigatePathViews(file, segments + i, count - i);
        }
        if (!overIt->isObject()) {
            return {};
        }
        over = overIt->toObject();
        file = file.value(segments[i]).toObject();
    }
    return mergedOver(file, over);
}

QJsonObject overlaidGroupObject(const QJsonObject& root, const QJsonObject& overlay, const QStringList& segments)
{
    if (segments.isEmpty()) {
        return {};
    }
    if (overlay.isEmpty()) {
        return navigatePath(root, segments);
    }
    QJsonObject file = root;
    QJsonObject over = overlay;
    for (qsizetype i = 0; i < segments.size(); ++i) {
        const auto overIt = over.constFind(segments[i]);
        if (overIt == over.constEnd()) {
            QJsonObject cur = file;
            for (qsizetype j = i; j < segments.size(); ++j) {
                const auto it = cur.constFind(segments[j]);
                if (it == cur.constEnd() || !it->isObject()) {
                    return {};
                }
                cur = it->toObject();
            }
            return cur;
        }
        if (!overIt->isObject()) {
            return {};
        }
        over = overIt->toObject();
        file = file.value(segments[i]).toObject();
    }
    return mergedOver(file, over);
}

void removeAtPathViews(QJsonObject& root, const QStringView* segments, int count)
{
    if (count <= 0 || count > MaxDotPathDepth) {
        return;
    }
    if (count == 1) {
        root.remove(segments[0]);
        return;
    }
    std::array<QJsonObject, MaxDotPathDepth> chain;
    for (int i = 0; i < count; ++i) {
        const QJsonObject& parent = (i == 0) ? root : chain[static_cast<size_t>(i - 1)];
        chain[static_cast<size_t>(i)] = parent.value(segments[i]).toObject();
    }
    const int parentIdx = count - 2;
    QJsonObject parentObj = chain[static_cast<size_t>(parentIdx)];
    parentObj.remove(segments[count - 1]);

    for (int i = parentIdx; i >= 1; --i) {
        QJsonObject grandparent = chain[static_cast<size_t>(i - 1)];
        if (parentObj.isEmpty()) {
            grandparent.remove(segments[i]);
        } else {
            grandparent.insert(segments[i], parentObj);
        }
        parentObj = grandparent;
    }
    if (parentObj.isEmpty()) {
        root.remove(segments[0]);
    } else {
        root.insert(segments[0], parentObj);
    }
}

void removeAtPath(QJsonObject& root, const QStringList& segments)
{
    if (segments.isEmpty()) {
        return;
    }
    if (segments.size() == 1) {
        root.remove(segments[0]);
        return;
    }
    const auto chain = buildDotPathChain(root, segments);
    const int parentIdx = segments.size() - 2;
    QJsonObject parentObj = chain[parentIdx];
    parentObj.remove(segments.last());

    for (int i = parentIdx; i >= 1; --i) {
        QJsonObject grandparent = chain[i - 1];
        if (parentObj.isEmpty()) {
            grandparent.remove(segments[i]);
        } else {
            grandparent[segments[i]] = parentObj;
        }
        parentObj = grandparent;
    }
    if (parentObj.isEmpty()) {
        root.remove(segments[0]);
    } else {
        root[segments[0]] = parentObj;
    }
}

} // namespace

// ─── Reading the backing file ──────────────────────────────────────────────

namespace {

/// What a read of the backing file found. Missing is a first run (or a
/// deliberate delete) and is not a failure. Unreadable covers an open failure,
/// a parse error and a non-object root alike. Blank is a file that is empty or
/// holds only white space, which refuses writes too. It is told apart so that
/// a caller can name the reason, and so that an overwriting flush keeps the
/// last readable document under an editor that saves in place.
enum class DiskRead {
    Missing,
    Ok,
    Blank,
    Unreadable,
};

/// Read and parse @p path into @p out. For Unreadable, the reason goes to
/// @p problem when the caller reports it itself, else to the log, naming what
/// @p consequence then happens. @p contentHash gets the SHA-256 of the bytes of
/// the file, parsed or not, and it becomes empty when no file was read.
DiskRead readDocument(const QString& path, QJsonObject& out, const char* consequence, QString* problem = nullptr,
                      QByteArray* contentHash = nullptr)
{
    const auto unreadable = [&](const QString& reason) {
        if (problem) {
            *problem = reason;
        } else {
            qWarning("PhosphorConfig::JsonBackend: %s — %s", qPrintable(reason), consequence);
        }
        return DiskRead::Unreadable;
    };
    if (contentHash) {
        contentHash->clear();
    }
    QFile f(path);
    if (!f.exists()) {
        return DiskRead::Missing;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        return unreadable(QStringLiteral("%1 cannot be read: %2").arg(path, f.errorString()));
    }
    QByteArray bytes = f.readAll();
    if (contentHash) {
        *contentHash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    }
    // As QIODevice::Text does it, but after the hash.
    bytes.replace('\r', "");
    if (bytes.trimmed().isEmpty()) {
        out = QJsonObject();
        return DiskRead::Blank;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError) {
        return unreadable(
            QStringLiteral("%1 does not parse: %2 at offset %3").arg(path, err.errorString()).arg(err.offset));
    }
    if (!doc.isObject()) {
        // Well-formed JSON that isn't an object (a bare array / literal at the
        // root). doc.object() would silently hand back {}, which must not be
        // mistaken for a first run.
        return unreadable(QStringLiteral("%1 does not hold a JSON object").arg(path));
    }
    out = doc.object();
    return DiskRead::Ok;
}

/// The file as it should be after this process's changes: @p theirs, which
/// the file holds now, with each change that @p ours makes to @p base laid
/// over it. A key that @p ours holds as @p base did keeps the value of
/// @p theirs, so a key that another process changed since this backend read
/// the file keeps that change. An object that both sides hold merges key by
/// key, at every depth. Any other value of @p ours that differs from
/// @p base replaces the value of @p theirs, and a key that @p ours removed
/// is removed. An object that @p ours removed loses only the keys that
/// @p base held, so a key that another process added to it stays.
QJsonObject mergeChanges(const QJsonObject& base, const QJsonObject& ours, const QJsonObject& theirs)
{
    QJsonObject merged = theirs;
    QStringList keys = base.keys();
    for (auto it = ours.constBegin(); it != ours.constEnd(); ++it) {
        if (!base.contains(it.key())) {
            keys.append(it.key());
        }
    }
    for (const QString& key : std::as_const(keys)) {
        const QJsonValue before = base.value(key);
        const QJsonValue now = ours.value(key);
        if (now == before) {
            continue;
        }
        const QJsonValue current = theirs.value(key);
        if (now.isUndefined()) {
            // A removed object, such as a group that lost its last key.
            if (before.isObject() && current.isObject()) {
                const QJsonObject rest = mergeChanges(before.toObject(), QJsonObject(), current.toObject());
                if (rest.isEmpty()) {
                    merged.remove(key);
                } else {
                    merged.insert(key, rest);
                }
            } else {
                merged.remove(key);
            }
            continue;
        }
        if (now.isObject() && (current.isObject() || current.isUndefined())) {
            const QJsonObject inner = mergeChanges(before.toObject(), now.toObject(), current.toObject());
            // An object that this process had and the other process removed
            // stays removed when none of this process's changes is left in it.
            if (before.isObject() && current.isUndefined() && inner.isEmpty()) {
                continue;
            }
            merged.insert(key, inner);
            continue;
        }
        merged.insert(key, now);
    }
    return merged;
}

} // namespace

// ─── JsonBackend::Data ──────────────────────────────────────────────────────

/// Bounded flat open-addressing cache mapping groupName to its resolved
/// QJsonObject. A generation counter invalidates entries whenever the JSON
/// root, overlay, or path resolver changes. At kMaxEntries (256 entries),
/// insert() clears all entries so the cache stays bounded.
struct GroupObjectCache
{
    static constexpr uint32_t kInvalid = std::numeric_limits<uint32_t>::max();
    static constexpr uint32_t kMaxEntries = 256;

    struct Bucket
    {
        size_t hash = 0;
        uint32_t index = kInvalid;
    };

    uint64_t stamp = 0;
    size_t seed = QHashSeed::globalSeed();
    std::vector<QString> keys;
    std::vector<QJsonObject> values;
    std::vector<Bucket> buckets;

    void reset(uint64_t newStamp) noexcept
    {
        stamp = newStamp;
        if (!keys.empty()) {
            keys.clear();
            values.clear();
            std::fill(buckets.begin(), buckets.end(), Bucket{});
        }
    }

    const QJsonObject* find(const QString& key, uint64_t currentStamp, size_t& outHash) const noexcept
    {
        outHash = qHash(key, seed);
        if (stamp != currentStamp || keys.empty() || buckets.empty()) {
            return nullptr;
        }
        const size_t mask = buckets.size() - 1U;
        size_t pos = outHash & mask;
        while (buckets[pos].index != kInvalid) {
            if (buckets[pos].hash == outHash && keys[buckets[pos].index] == key) {
                return &values[buckets[pos].index];
            }
            pos = (pos + 1U) & mask;
        }
        return nullptr;
    }

    const QJsonObject& insert(const QString& key, size_t hash, QJsonObject obj, uint64_t currentStamp)
    {
        if (stamp != currentStamp || keys.size() >= kMaxEntries) {
            reset(currentStamp);
        }
        const size_t nextSize = keys.size() + 1U;
        if (buckets.empty() || nextSize * 2U > buckets.size()) {
            const size_t newCap = buckets.empty() ? 32U : (buckets.size() * 2U);
            std::vector<Bucket> grown(newCap);
            const size_t mask = newCap - 1U;
            for (uint32_t i = 0; i < static_cast<uint32_t>(keys.size()); ++i) {
                const size_t h = qHash(keys[i], seed);
                size_t p = h & mask;
                while (grown[p].index != kInvalid) {
                    p = (p + 1U) & mask;
                }
                grown[p] = Bucket{h, i};
            }
            buckets = std::move(grown);
        }
        const uint32_t idx = static_cast<uint32_t>(keys.size());
        keys.push_back(key);
        values.push_back(std::move(obj));
        const size_t mask = buckets.size() - 1U;
        size_t pos = hash & mask;
        while (buckets[pos].index != kInvalid) {
            pos = (pos + 1U) & mask;
        }
        buckets[pos] = Bucket{hash, idx};
        return values.back();
    }
};

struct JsonBackend::Data
{
    QString filePath;
    QJsonObject root;
    /// The document the file held when this backend last read or wrote it
    /// successfully: refreshed by every successful load, flush and migration
    /// commit. A flush that merged a change of another process into the file
    /// leaves that change here, not in @c root. A reparse that finds
    /// the file unreadable falls back to it rather than to {}, so a
    /// hand-broken file reads as "unchanged" instead of "every key reset".
    /// The overlay is not part of it, being kept apart from root.
    QJsonObject lastGoodRoot;
    /// Read-only layer over @c root (see @c setOverlay). Kept apart from it so
    /// nothing that writes, syncs or snapshots @c root can ever carry it.
    QJsonObject overlay;
    uint64_t rootVersion = 1;
    uint64_t effectiveVersion = 1;
    mutable GroupObjectCache storedCache;
    mutable GroupObjectCache effectiveCache;

    const QJsonObject& cachedStoredGroup(const QString& groupName, const char* caller) const;
    const QJsonObject& cachedEffectiveGroup(const QString& groupName, const char* caller) const;
    bool dirty = false;
    /// The most recent load, or the check a flush makes when the file has
    /// changed since, found a file it could not read (open failure, parse
    /// error, non-object root) or an empty one. Writes are refused while it
    /// is set, because d->root is then a stand-in rather than what disk holds,
    /// and a whole-document flush would overwrite the user's file with it.
    bool loadFailed = false;
    /// Load::Deferred and no load yet: d->root is not the file, so writes
    /// are refused, as for an unreadable file, but with no file to blame.
    bool notLoaded = false;
    /// The most recent load found a file of only white space (see blankFile).
    bool blank = false;
    /// See loadedFileHash.
    QByteArray loadedHash;
    /// See setConversionCheck and setRequiresCurrentVersion.
    std::function<bool(const QJsonObject&)> isConversionDue;
    bool requiresCurrentVersion = false;
    /// See waitsForConversion.
    mutable bool waitsForConversion = false;
    /// readDocument() of @c filePath. A file whose conversion is due is Unreadable.
    DiskRead read(QJsonObject& out, const char* consequence, QString* problem = nullptr,
                  QByteArray* contentHash = nullptr) const
    {
        const DiskRead result = readDocument(filePath, out, consequence, problem, contentHash);
        QString reason;
        if (result == DiskRead::Ok && requiresCurrentVersion && isOld(out)) {
            reason = QStringLiteral("%1 has an old schema version and is not migrated yet").arg(filePath);
        } else if ((result == DiskRead::Ok || result == DiskRead::Missing) && isConversionDue && isConversionDue(out)) {
            reason = QStringLiteral("the conversion of older settings into %1 is still due").arg(filePath);
        }
        waitsForConversion = !reason.isEmpty();
        if (!waitsForConversion) {
            return result;
        }
        if (problem) {
            *problem = reason;
        } else {
            qWarning("PhosphorConfig::JsonBackend: %s — %s", qPrintable(reason), consequence);
        }
        return DiskRead::Unreadable;
    }
    /// Whether @p content has an older version than the stamp. See needsMigration for a document without a version.
    bool isOld(const QJsonObject& content) const
    {
        return !versionStampKey.isEmpty() && !content.isEmpty()
            && content.value(versionStampKey).toInt(needsMigration(content) ? 1 : versionStampValue)
            < versionStampValue;
    }
    /// setOverwriteUnreadable: a failed load does not block writes.
    bool overwriteUnreadable = false;
    /// See setLockTimeout and lockTimedOut.
    std::optional<std::chrono::milliseconds> lockTimeout;
    bool lockTimedOut = false;
    /// The document that the changes of this process are measured from:
    /// @c root as of the last load, flush or migration commit. A flush writes
    /// only what differs between it and @c root over the file as it is then
    /// (see @c mergeChanges), so a change that another process made to the
    /// file since is kept.
    QJsonObject base;
    int activeGroupCount = 0;
    std::shared_ptr<IGroupPathResolver> resolver;
    QString rootGroupName = QStringLiteral("General");
    QString versionStampKey;
    int versionStampValue = 0;

    /// Whether @p content, which the file holds, can be from an old schema
    /// version. A document without a version is version 1 (see
    /// MigrationRunner::readVersion()), so a stamp of a newer version would
    /// stop its migration for good. When this backend knew the file with the
    /// current version, only the key went away, for example in an edit by hand.
    /// With a conversion check, that check speaks for such a document. The
    /// document is no old one when a read let it pass.
    bool needsMigration(const QJsonObject& content) const
    {
        return versionStampValue > 1 && !content.isEmpty() && !content.contains(versionStampKey) && !knewCurrentVersion
            && (!isConversionDue || requiresCurrentVersion);
    }
    void setBase()
    {
        base = root;
        knewCurrentVersion |= isCurrent(base);
    }
    bool isCurrent(const QJsonObject& document) const
    {
        return !versionStampKey.isEmpty() && document.value(versionStampKey).toInt() >= versionStampValue;
    }
    bool knewCurrentVersion = false;
    /// Takes the version that the file has now into @c root. No change of the
    /// document, so @c base must follow it.
    void takeVersionOf(const QJsonObject& written)
    {
        if (!versionStampKey.isEmpty() && written.contains(versionStampKey) && !root.contains(versionStampKey)) {
            root[versionStampKey] = written.value(versionStampKey);
            ++rootVersion;
            ++effectiveVersion;
        }
    }
    void stamp(QJsonObject& document) const
    {
        if (!versionStampKey.isEmpty() && !document.contains(versionStampKey)) {
            document[versionStampKey] = versionStampValue;
        }
    }

    /// Per-instance warn-once sink keyed by "<tag>:<key>". Scoped to the
    /// backend so each test (or each process-level backend instance) gets a
    /// fresh dedup cache — otherwise a warning emitted during one test
    /// silences the same warning in every subsequent test in the same
    /// process, breaking QTest::ignoreMessage expectations. JsonBackend is
    /// single-threaded by contract so no synchronization is needed.
    QSet<QString> warnedKeys;

    /// Sync-timing policy. Synchronous (default) keeps the pre-policy
    /// behavior where @c sync() flushes inline. Deferred trades that for
    /// a debounced write — see @c setSyncPolicy for the contract.
    JsonBackend::SyncPolicy syncPolicy = JsonBackend::SyncPolicy::Synchronous;
    int syncDebounceMs = 500;
    /// Owned only when syncPolicy == Deferred. Reset to null on switch back
    /// to Synchronous so the main-thread event loop doesn't keep firing an
    /// orphan callback at the old cadence. QTimer is a QObject so the
    /// unique_ptr handles the parentless-lifetime cleanup.
    std::unique_ptr<QTimer> syncDebounceTimer;
};

// ─── Path resolution (shared by groups + backend) ───────────────────────────

namespace {
/// Returns the JSON path to use for @p groupName. Empty list means "malformed,
/// refuse the operation". Single-segment lists map to a flat top-level key.
/// Takes only what it needs — the resolver — instead of the full private
/// @c JsonBackend::Data, so this stays a file-scope helper.
QStringList resolvePath(const std::shared_ptr<IGroupPathResolver>& resolver, const QString& groupName,
                        const char* caller)
{
    if (resolver) {
        if (auto custom = resolver->toJsonPath(groupName)) {
            return *custom;
        }
    }
    if (groupName.contains(QLatin1Char('.'))) {
        return splitDotPath(groupName, caller);
    }
    if (groupName.isEmpty()) {
        qWarning("PhosphorConfig::JsonBackend (%s): empty group name", caller);
        return {};
    }
    return {groupName};
}
} // namespace

// ─── JsonGroup ──────────────────────────────────────────────────────────────

JsonGroup::JsonGroup(QJsonObject& root, QString groupName, JsonBackend* backend, View view)
    : m_root(root)
    , m_groupName(std::move(groupName))
    , m_backend(backend)
    , m_view(view)
{
    const int count = m_backend->activeGroupCount();
    if (count != 0) {
        // Release-mode safety net: when NDEBUG strips the assert below, we
        // still refuse to let this group mutate the shared root so the
        // already-live group retains sole ownership of writes. Reads go
        // through because they only observe the shared root, not mutate it.
        //
        // Disabled groups DON'T bump the active-group counter — if they did,
        // a third legitimate group constructed after the concurrent pair
        // would observe an inflated count and disable itself too, cascading
        // the failure indefinitely.
        m_disabled = true;
        qCritical(
            "PhosphorConfig::JsonGroup: refusing writes on group '%s' — %d other group(s) still active on this "
            "backend. Destroy them first; this instance is read-only for the remainder of its lifetime.",
            qPrintable(m_groupName), count);
    }
    Q_ASSERT_X(count == 0, "PhosphorConfig::JsonGroup", "Another JsonGroup is still alive — destroy it first");
    if (!m_disabled) {
        m_backend->incActiveGroupCount();
    }
}

JsonGroup::~JsonGroup()
{
    // Mirror the constructor: only disabled groups skipped the increment, so
    // they must also skip the decrement or the counter would drift negative.
    if (!m_disabled) {
        m_backend->decActiveGroupCount();
    }
}

bool JsonGroup::refuseWrite(const char* op) const
{
    if (!m_disabled) {
        return false;
    }
    qWarning("PhosphorConfig::JsonGroup: dropping %s on group '%s' (disabled due to single-active-group violation)", op,
             qPrintable(m_groupName));
    return true;
}

namespace {

QJsonObject resolveEffectiveGroupObject(const QJsonObject& root, const QJsonObject& overlay,
                                        const std::shared_ptr<IGroupPathResolver>& resolver, const QString& groupName,
                                        const char* caller)
{
    if (resolver) {
        if (auto custom = resolver->toJsonPath(groupName)) {
            return overlaidGroupObject(root, overlay, *custom);
        }
    }
    std::array<QStringView, MaxDotPathDepth> views;
    const int count = splitDotPathViews(groupName, views, caller);
    return overlaidGroupObjectViews(root, overlay, views.data(), count);
}

QJsonObject resolveStoredGroupObject(const QJsonObject& root, const std::shared_ptr<IGroupPathResolver>& resolver,
                                     const QString& groupName, const char* caller)
{
    if (resolver) {
        if (auto custom = resolver->toJsonPath(groupName)) {
            return navigatePath(root, *custom);
        }
    }
    std::array<QStringView, MaxDotPathDepth> views;
    const int count = splitDotPathViews(groupName, views, caller);
    return navigatePathViews(root, views.data(), count);
}

QString extractJsonString(const QJsonObject& obj, const QString& key, const QString& defaultValue)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        return defaultValue;
    }
    return jsonValueToString(it.value(), defaultValue);
}

int extractJsonInt(const QJsonObject& obj, const QString& key, int defaultValue,
                   bool (*warnFn)(void*, const char*, const QString&), void* warnCtx)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        return defaultValue;
    }
    const QJsonValue val = it.value();
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (d >= static_cast<double>(std::numeric_limits<int>::min())
            && d <= static_cast<double>(std::numeric_limits<int>::max())) {
            const int result = static_cast<int>(d);
            if (d != static_cast<double>(result) && warnFn(warnCtx, "readInt.trunc", key)) {
                qWarning(
                    "PhosphorConfig::JsonGroup: key '%s' contains non-integer double %g, truncating to %d "
                    "(further truncations on this key will be suppressed)",
                    qPrintable(key), d, result);
            }
            return result;
        }
        if (warnFn(warnCtx, "readInt.oor", key)) {
            qWarning(
                "PhosphorConfig::JsonGroup: key '%s' contains double %g outside int range, using default %d "
                "(further out-of-range reads on this key will be suppressed)",
                qPrintable(key), d, defaultValue);
        }
        return defaultValue;
    }
    if (val.isString()) {
        bool ok = false;
        const int result = val.toString().toInt(&ok);
        return ok ? result : defaultValue;
    }
    return defaultValue;
}

bool extractJsonBool(const QJsonObject& obj, const QString& key, bool defaultValue)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        return defaultValue;
    }
    const QJsonValue val = it.value();
    if (val.isBool()) {
        return val.toBool();
    }
    if (val.isString()) {
        const QString s = val.toString();
        const QStringView sv(s);
        if (sv.compare(QLatin1StringView("true"), Qt::CaseInsensitive) == 0 || sv == QLatin1StringView("1")
            || sv.compare(QLatin1StringView("yes"), Qt::CaseInsensitive) == 0
            || sv.compare(QLatin1StringView("on"), Qt::CaseInsensitive) == 0) {
            return true;
        }
        if (sv.compare(QLatin1StringView("false"), Qt::CaseInsensitive) == 0 || sv == QLatin1StringView("0")
            || sv.compare(QLatin1StringView("no"), Qt::CaseInsensitive) == 0
            || sv.compare(QLatin1StringView("off"), Qt::CaseInsensitive) == 0) {
            return false;
        }
    }
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (d == 0.0) {
            return false;
        }
        if (d == 1.0) {
            return true;
        }
    }
    return defaultValue;
}

double extractJsonDouble(const QJsonObject& obj, const QString& key, double defaultValue)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        return defaultValue;
    }
    const QJsonValue val = it.value();
    if (val.isDouble()) {
        return val.toDouble();
    }
    if (val.isString()) {
        bool ok = false;
        const double result = val.toString().toDouble(&ok);
        return ok ? result : defaultValue;
    }
    return defaultValue;
}

QColor extractJsonColor(const QJsonObject& obj, const QString& key, const QColor& defaultValue)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        return defaultValue;
    }
    const QString s = it.value().toString();
    if (s.isEmpty()) {
        return defaultValue;
    }
    if (s.startsWith(QLatin1Char('#'))) {
        QColor c(s);
        return c.isValid() ? c : defaultValue;
    }

    // KConfig r,g,b[,a] comma format parsed without allocating QStringList.
    const QStringView view(s);
    std::array<QStringView, 4> parts;
    int partCount = 0;
    qsizetype pos = 0;
    const qsizetype len = view.size();
    while (pos <= len && partCount < 4) {
        const qsizetype comma = view.indexOf(QLatin1Char(','), pos);
        const qsizetype end = (comma < 0) ? len : comma;
        parts[static_cast<size_t>(partCount++)] = view.sliced(pos, end - pos);
        if (comma < 0) {
            break;
        }
        pos = comma + 1;
    }
    if (partCount >= 3) {
        bool okR = false;
        bool okG = false;
        bool okB = false;
        const int r = parts[0].trimmed().toInt(&okR);
        const int g = parts[1].trimmed().toInt(&okG);
        const int b = parts[2].trimmed().toInt(&okB);
        if (okR && okG && okB) {
            int a = 255;
            if (partCount >= 4) {
                bool okA = false;
                a = parts[3].trimmed().toInt(&okA);
                if (!okA) {
                    a = 255;
                }
            }
            QColor c(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255), qBound(0, a, 255));
            return c.isValid() ? c : defaultValue;
        }
    }
    return defaultValue;
}

QJsonValue extractJsonValue(const QJsonObject& obj, const QString& key, const QJsonValue& defaultValue)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        return defaultValue;
    }
    return it.value();
}

} // namespace

const QJsonObject& JsonBackend::Data::cachedStoredGroup(const QString& groupName, const char* caller) const
{
    size_t hash = 0;
    if (const QJsonObject* cached = storedCache.find(groupName, rootVersion, hash)) {
        return *cached;
    }
    return storedCache.insert(groupName, hash, resolveStoredGroupObject(root, resolver, groupName, caller),
                              rootVersion);
}

const QJsonObject& JsonBackend::Data::cachedEffectiveGroup(const QString& groupName, const char* caller) const
{
    if (overlay.isEmpty()) {
        return cachedStoredGroup(groupName, caller);
    }
    size_t hash = 0;
    if (const QJsonObject* cached = effectiveCache.find(groupName, effectiveVersion, hash)) {
        return *cached;
    }
    return effectiveCache.insert(
        groupName, hash, resolveEffectiveGroupObject(root, overlay, resolver, groupName, caller), effectiveVersion);
}

QJsonObject JsonGroup::groupObject() const
{
    if (m_view == View::Persisted) {
        return storedGroupObject();
    }
    if (&m_root == &m_backend->d->root) {
        return m_backend->d->cachedEffectiveGroup(m_groupName, "JsonGroup::groupObject");
    }
    return resolveEffectiveGroupObject(m_root, m_backend->d->overlay, m_backend->d->resolver, m_groupName,
                                       "JsonGroup::groupObject");
}

QJsonObject JsonGroup::storedGroupObject() const
{
    if (&m_root == &m_backend->d->root) {
        return m_backend->d->cachedStoredGroup(m_groupName, "JsonGroup::storedGroupObject");
    }
    return resolveStoredGroupObject(m_root, m_backend->d->resolver, m_groupName, "JsonGroup::storedGroupObject");
}

void JsonGroup::setGroupObject(const QJsonObject& obj)
{
    if (m_backend->d->resolver) {
        if (auto custom = m_backend->d->resolver->toJsonPath(m_groupName)) {
            if (custom->isEmpty()) {
                qWarning("PhosphorConfig::JsonGroup: refusing write to malformed group '%s'", qPrintable(m_groupName));
                return;
            }
            const auto chain = buildDotPathChain(m_root, *custom);
            if (chain.last() == obj) {
                return;
            }
            writeAtPathWithChain(m_root, *custom, chain, obj);
            m_backend->markDirty();
            return;
        }
    }
    std::array<QStringView, MaxDotPathDepth> views;
    const int count = splitDotPathViews(m_groupName, views, "JsonGroup::setGroupObject");
    if (count == 0) {
        qWarning("PhosphorConfig::JsonGroup: refusing write to malformed group '%s'", qPrintable(m_groupName));
        return;
    }
    if (writeAtPathViews(m_root, views.data(), count, obj)) {
        m_backend->markDirty();
    }
}

QString JsonGroup::readString(const QString& key, const QString& defaultValue) const
{
    return extractJsonString(groupObject(), key, defaultValue);
}

int JsonGroup::readInt(const QString& key, int defaultValue) const
{
    return extractJsonInt(
        groupObject(), key, defaultValue,
        [](void* ctx, const char* tag, const QString& k) {
            return static_cast<JsonBackend*>(ctx)->shouldWarnOnce(tag, k);
        },
        m_backend);
}

bool JsonGroup::readBool(const QString& key, bool defaultValue) const
{
    return extractJsonBool(groupObject(), key, defaultValue);
}

double JsonGroup::readDouble(const QString& key, double defaultValue) const
{
    return extractJsonDouble(groupObject(), key, defaultValue);
}

QColor JsonGroup::readColor(const QString& key, const QColor& defaultValue) const
{
    return extractJsonColor(groupObject(), key, defaultValue);
}

void JsonGroup::writeString(const QString& key, const QString& value)
{
    if (refuseWrite("writeString")) {
        return;
    }
    QJsonObject obj = storedGroupObject();
    obj[key] = value;
    setGroupObject(obj);
}

void JsonGroup::writeJson(const QString& key, const QJsonValue& value)
{
    if (refuseWrite("writeJson")) {
        return;
    }
    // Store the QJsonValue natively — no string round-trip. Callers that need
    // structure-preserving storage (e.g. @c Store::write for QVariantList /
    // QVariantMap, trigger lists, per-algorithm settings) reach through here
    // instead of relying on data-dependent shape inference in writeString.
    QJsonObject obj = storedGroupObject();
    obj[key] = value;
    setGroupObject(obj);
}

QJsonValue JsonGroup::readJson(const QString& key, const QJsonValue& defaultValue) const
{
    return extractJsonValue(groupObject(), key, defaultValue);
}

void JsonGroup::writeInt(const QString& key, int value)
{
    if (refuseWrite("writeInt")) {
        return;
    }
    QJsonObject obj = storedGroupObject();
    obj[key] = value;
    setGroupObject(obj);
}

void JsonGroup::writeBool(const QString& key, bool value)
{
    if (refuseWrite("writeBool")) {
        return;
    }
    QJsonObject obj = storedGroupObject();
    obj[key] = value;
    setGroupObject(obj);
}

void JsonGroup::writeDouble(const QString& key, double value)
{
    if (refuseWrite("writeDouble")) {
        return;
    }
    QJsonObject obj = storedGroupObject();
    obj[key] = value;
    setGroupObject(obj);
}

void JsonGroup::writeColor(const QString& key, const QColor& value)
{
    if (refuseWrite("writeColor")) {
        return;
    }
    QJsonObject obj = storedGroupObject();
    obj[key] = value.name(QColor::HexArgb);
    setGroupObject(obj);
}

bool JsonGroup::hasKey(const QString& key) const
{
    // Report any existing value — scalar OR object. Schema-declared keys with
    // structured values (QVariantMap, nested JSON) land as JSON objects on
    // disk, and hiding them here silently breaks Store::write's equality
    // short-circuit and Store::reset's "is there a stored value?" guard.
    //
    // The "purge stale keys without clobbering declared descendants" concern
    // that originally motivated the object-filter is handled by keyList(),
    // which iterates scalar leaves only — purge loops must use keyList(),
    // not hasKey().
    return groupObject().contains(key);
}

void JsonGroup::deleteKey(const QString& key)
{
    if (refuseWrite("deleteKey")) {
        return;
    }
    QJsonObject obj = storedGroupObject();
    if (!obj.contains(key)) {
        return;
    }
    obj.remove(key);
    if (obj.isEmpty()) {
        // Prune the group itself rather than leaving a {} husk on disk,
        // matching removeAtPath's empty-parent pruning behavior.
        if (m_backend->d->resolver) {
            if (auto custom = m_backend->d->resolver->toJsonPath(m_groupName)) {
                if (!custom->isEmpty()) {
                    removeAtPath(m_root, *custom);
                    m_backend->markDirty();
                    return;
                }
                return;
            }
        }
        std::array<QStringView, MaxDotPathDepth> views;
        const int count = splitDotPathViews(m_groupName, views, "JsonGroup::deleteKey");
        if (count > 0) {
            removeAtPathViews(m_root, views.data(), count);
            m_backend->markDirty();
            return;
        }
    }
    setGroupObject(obj);
}

QStringList JsonGroup::keyList() const
{
    QStringList keys;
    const QJsonObject obj = groupObject();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        // Scalar leaves only — nested object children are sub-groups, not keys
        // on this group. A Store-claimed descendant (e.g. "Snapping.Behavior"
        // is an ancestor of "Snapping.Behavior.ZoneSpan") is filtered out here
        // so a consumer purging stale keys can iterate keyList() without
        // clobbering declared sub-group contents.
        if (!it.value().isObject()) {
            keys.append(it.key());
        }
    }
    return keys;
}

// ─── JsonBackend ────────────────────────────────────────────────────────────

JsonBackend::JsonBackend(QString filePath, Load load)
    : d(std::make_unique<Data>())
{
    d->filePath = std::move(filePath);
    if (load == Load::Deferred) {
        d->notLoaded = true;
        return;
    }
    loadFromDisk();
}

JsonBackend::~JsonBackend()
{
    Q_ASSERT_X(d->activeGroupCount == 0, "PhosphorConfig::JsonBackend::~JsonBackend",
               "JsonGroup still alive when backend is being destroyed");
    // Release-build pair. reparseConfiguration, deleteGroup and replaceRoot all
    // refuse when a group is live; a destructor cannot refuse, and the
    // consequence is concrete rather than theoretical — JsonGroup::~JsonGroup
    // calls decActiveGroupCount() on m_backend, which is about to dangle. So at
    // least make the use-after-free diagnosable instead of silent.
    if (d->activeGroupCount != 0) {
        qCritical(
            "PhosphorConfig::JsonBackend: destroyed with %d live JsonGroup view(s) — "
            "each now holds a dangling backend pointer",
            d->activeGroupCount);
    }
    // Flush any dirty in-memory state to disk before destruction. Covers
    // both Deferred mode (pending debounce timer) and Synchronous mode where
    // a consumer has written without calling sync() — matching QSettings'
    // auto-sync-on-destroy behavior so process shutdown doesn't silently
    // drop user changes. flushPending cancels any pending timer and routes
    // through flushNow, which is a no-op when clean.
    if (d->dirty) {
        flushPending();
    }
}

void JsonBackend::loadFromDisk(QString* problem)
{
    // An unreadable file falls back to the last readable document and flags
    // the load as failed; see Data::loadFailed for why writes are then
    // refused. A missing file is NOT a failure: it is a first run (or a
    // deliberate delete), and starting empty with writes allowed is correct.
    d->notLoaded = false;
    QJsonObject doc;
    const DiskRead read = d->read(doc, "keeping the last readable state", problem, &d->loadedHash);
    d->blank = read == DiskRead::Blank;
    switch (read) {
    case DiskRead::Missing:
        d->root = QJsonObject();
        d->lastGoodRoot = QJsonObject();
        d->loadFailed = false;
        break;
    case DiskRead::Unreadable:
        d->root = d->lastGoodRoot;
        d->loadFailed = true;
        break;
    case DiskRead::Blank:
        // An editor that saves in place empties the file before it writes, and
        // a crash can leave the file empty. Another process can still run with
        // the settings of before. A flush of this process would hold only its
        // own changes, and the other process would then lose the rest. So an
        // empty file refuses writes also when this process read no settings yet.
        if (!problem) {
            qWarning("PhosphorConfig::JsonBackend: %s is empty, keeping the last readable state",
                     qPrintable(d->filePath));
        }
        d->root = d->lastGoodRoot;
        d->loadFailed = true;
        break;
    case DiskRead::Ok:
        d->root = std::move(doc);
        d->lastGoodRoot = d->root;
        d->loadFailed = false;
        break;
    }
    d->setBase();
    ++d->rootVersion;
    ++d->effectiveVersion;
    d->storedCache.reset(d->rootVersion);
    d->effectiveCache.reset(d->effectiveVersion);
}

void JsonBackend::setOverwriteUnreadable(bool overwrite)
{
    d->overwriteUnreadable = overwrite;
}

void JsonBackend::setConversionCheck(std::function<bool(const QJsonObject& document)> isDue)
{
    d->isConversionDue = std::move(isDue);
    loadAgainWithRules();
}

void JsonBackend::setRequiresCurrentVersion(bool required)
{
    d->requiresCurrentVersion = required;
    loadAgainWithRules();
}

void JsonBackend::loadAgainWithRules()
{
    if (d->notLoaded || d->dirty) {
        return;
    }
    // The load before the rule can have taken a document that the rule refuses.
    d->lastGoodRoot = QJsonObject();
    loadFromDisk();
}

bool JsonBackend::waitsForConversion() const
{
    return d->waitsForConversion;
}

bool JsonBackend::loadFailed() const
{
    return d->loadFailed;
}

bool JsonBackend::blankFile() const
{
    return d->blank;
}

QByteArray JsonBackend::loadedFileHash() const
{
    return d->loadedHash;
}

void JsonBackend::markDirty()
{
    d->dirty = true;
    ++d->rootVersion;
    ++d->effectiveVersion;
    d->storedCache.reset(d->rootVersion);
    d->effectiveCache.reset(d->effectiveVersion);
}

void JsonBackend::incActiveGroupCount()
{
    ++d->activeGroupCount;
}

void JsonBackend::decActiveGroupCount()
{
    --d->activeGroupCount;
}

int JsonBackend::activeGroupCount() const
{
    return d->activeGroupCount;
}

bool JsonBackend::shouldWarnOnce(const char* tag, const QString& key)
{
    const QString id = QLatin1String(tag) + QLatin1Char(':') + key;
    if (d->warnedKeys.contains(id)) {
        return false;
    }
    if (d->warnedKeys.size() < MaxWarnOnceEntries) {
        d->warnedKeys.insert(id);
    }
    return true;
}

std::unique_ptr<IGroup> JsonBackend::group(const QString& name)
{
    return std::make_unique<JsonGroup>(d->root, name, this);
}

std::unique_ptr<IGroup> JsonBackend::persistedGroup(const QString& name)
{
    return std::make_unique<JsonGroup>(d->root, name, this, JsonGroup::View::Persisted);
}

QString JsonBackend::readGroupString(const QString& groupName, const QString& key, const QString& defaultValue)
{
    return extractJsonString(d->cachedEffectiveGroup(groupName, "JsonBackend::readGroupString"), key, defaultValue);
}

int JsonBackend::readGroupInt(const QString& groupName, const QString& key, int defaultValue)
{
    return extractJsonInt(
        d->cachedEffectiveGroup(groupName, "JsonBackend::readGroupInt"), key, defaultValue,
        [](void* ctx, const char* tag, const QString& k) {
            return static_cast<JsonBackend*>(ctx)->shouldWarnOnce(tag, k);
        },
        this);
}

bool JsonBackend::readGroupBool(const QString& groupName, const QString& key, bool defaultValue)
{
    return extractJsonBool(d->cachedEffectiveGroup(groupName, "JsonBackend::readGroupBool"), key, defaultValue);
}

double JsonBackend::readGroupDouble(const QString& groupName, const QString& key, double defaultValue)
{
    return extractJsonDouble(d->cachedEffectiveGroup(groupName, "JsonBackend::readGroupDouble"), key, defaultValue);
}

QColor JsonBackend::readGroupColor(const QString& groupName, const QString& key, const QColor& defaultValue)
{
    return extractJsonColor(d->cachedEffectiveGroup(groupName, "JsonBackend::readGroupColor"), key, defaultValue);
}

QJsonValue JsonBackend::readGroupJson(const QString& groupName, const QString& key, const QJsonValue& defaultValue)
{
    return extractJsonValue(d->cachedEffectiveGroup(groupName, "JsonBackend::readGroupJson"), key, defaultValue);
}

bool JsonBackend::groupHasKey(const QString& groupName, const QString& key)
{
    return d->cachedEffectiveGroup(groupName, "JsonBackend::groupHasKey").contains(key);
}

void JsonBackend::setOverlay(const QJsonObject& overlay)
{
    d->overlay = overlay;
    ++d->effectiveVersion;
    if (d->overlay.isEmpty()) {
        d->effectiveCache.reset(d->effectiveVersion);
    }
}

QJsonObject JsonBackend::overlay() const
{
    return d->overlay;
}

void JsonBackend::reparseConfiguration()
{
    Q_ASSERT_X(d->activeGroupCount == 0, "PhosphorConfig::JsonBackend::reparseConfiguration",
               "Cannot reparse while JsonGroup instances are alive");
    // Release-build pair for the assert above: reloading d->root under a
    // live JsonGroup view gives it inconsistent reads (and can drop its
    // writes). Skipping the reload degrades safely — the caller keeps
    // reading the cached document, which is the pre-reparse status quo.
    if (d->activeGroupCount != 0) {
        qWarning(
            "PhosphorConfig::JsonBackend: reparseConfiguration called with %d live group view(s) — skipping "
            "reload to keep them valid",
            d->activeGroupCount);
        return;
    }
    // Replaces the backend's own document (the last good one if the file no
    // longer parses). The overlay is not file state, so it is kept and laid
    // over the reloaded values.
    loadFromDisk();
    d->dirty = false;
}

QString JsonBackend::reload()
{
    Q_ASSERT_X(d->activeGroupCount == 0, "PhosphorConfig::JsonBackend::reload",
               "Cannot reload while JsonGroup instances are alive");
    // Release-build pair, as for reparseConfiguration: the document stays.
    if (d->activeGroupCount != 0) {
        return QStringLiteral("%1 was not reloaded: %2 group view(s) are open")
            .arg(d->filePath)
            .arg(d->activeGroupCount);
    }
    QString problem;
    loadFromDisk(&problem);
    d->dirty = false;
    return problem;
}

bool JsonBackend::sync()
{
    if (!d->dirty) {
        return true;
    }
    if (d->syncPolicy == SyncPolicy::Deferred && d->syncDebounceTimer) {
        // Coalesce: restart the debounce window. The actual flush happens
        // on timeout via the lambda installed by setSyncPolicy. Returning
        // true here means "request accepted", not "committed" — callers
        // that need a committed state use flushPending() or switch to
        // Synchronous policy. Documented on SyncPolicy::Deferred.
        d->syncDebounceTimer->start();
        return true;
    }
    return flushNow();
}

bool JsonBackend::flushNow()
{
    d->lockTimedOut = false;
    if (!d->dirty) {
        return true;
    }
    if (d->notLoaded) {
        // Load::Deferred and never loaded: the root is not what the file
        // holds, and setOverwriteUnreadable does not make it so.
        qWarning("PhosphorConfig::JsonBackend: refusing to write %s — it was not loaded yet", qPrintable(d->filePath));
        return false;
    }
    if (d->loadFailed && !d->overwriteUnreadable) {
        // The file holds something this backend could not read, so a write
        // would replace it with this process's state. The backend stays
        // dirty. This keeps the edit in memory, and it keeps a clean-backend
        // refresh from reparsing over it. The reparse that clears the refusal
        // once the file is repaired replaces the in-memory document, edits
        // included. A caller that wants to keep them applies them again after
        // the reparse, as Settings does through reloadPreservingLocalEdits.
        qWarning("PhosphorConfig::JsonBackend: refusing to write %s — it could not be read", qPrintable(d->filePath));
        return false;
    }

    // Serialize the entire read -> 3-way merge -> atomic write critical section
    // with an advisory file lock so concurrent writers never lose each other's
    // edits in the window between reading the disk file and committing QSaveFile.
    const auto lock = PhosphorFsLoader::FileLock::acquire(d->filePath, static_cast<int>(lockTimeout().count()));
    d->lockTimedOut = lock.timedOut();
    if (!lock.isLocked()) {
        qWarning("PhosphorConfig::JsonBackend: failed to acquire lock for %s", qPrintable(d->filePath));
        return false;
    }

    // Another process can have written the file since this backend last read
    // or wrote it, so the flush reads it again and writes only this
    // process's changes over it (see mergeChanges). A whole-document write
    // would put back the old value of every key that the other process
    // changed. The read also catches a file broken since the last load, such
    // as a hand edit with a typo, which most writers flush over without a
    // reparse first.
    QJsonObject theirs;
    QString unreadable;
    const DiskRead read = d->read(theirs, "not overwriting it", d->overwriteUnreadable ? &unreadable : nullptr);
    if (read == DiskRead::Unreadable && !d->overwriteUnreadable) {
        d->loadFailed = true;
        d->blank = false;
        qWarning("PhosphorConfig::JsonBackend: refusing to write %s because it could not be read",
                 qPrintable(d->filePath));
        return false;
    }
    if (read == DiskRead::Blank && !d->overwriteUnreadable) {
        d->loadFailed = true;
        d->blank = true;
        qWarning("PhosphorConfig::JsonBackend: refusing to write %s because it is empty", qPrintable(d->filePath));
        return false;
    }

    QJsonObject merged;
    bool isOld = false;
    if (read == DiskRead::Unreadable || (d->loadFailed && read == DiskRead::Missing)) {
        // setOverwriteUnreadable over a file that does not read, or that is
        // gone since a load that failed. Nothing in the file is worth keeping,
        // so the document replaces it whole. A file that reads again can hold
        // the settings of another process, so it is merged below.
        merged = d->root;
        isOld = d->needsMigration(d->base);
    } else {
        if (read == DiskRead::Blank) {
            // An editor that saves in place empties the file before it
            // writes. Keys that this process did not change are not taken as
            // removed.
            theirs = d->lastGoodRoot;
        } else if (!d->versionStampKey.isEmpty() && theirs.contains(d->versionStampKey)
                   && theirs.value(d->versionStampKey)
                       != d->base.value(d->versionStampKey)
                              .toInt(d->needsMigration(d->base) ? 1 : d->versionStampValue)) {
            // Another process migrated the file to another schema version
            // since this backend read it. The keys of this process have the
            // shape of the old version, so they would not belong in it.
            qWarning(
                "PhosphorConfig::JsonBackend: refusing to write %s because another process changed its schema version",
                qPrintable(d->filePath));
            return false;
        }
        merged = mergeChanges(d->base, d->root, theirs);
        // This process changed nothing that the file does not hold already,
        // for example because an edit was undone in memory, such as a
        // discarded staged edit. A write would only make the file watchers of
        // other processes see a change. The check comes before the version
        // stamp, so a file that has no stamp is not written for the stamp
        // alone.
        if (read != DiskRead::Blank && merged == theirs) {
            d->takeVersionOf(theirs);
            d->setBase();
            d->lastGoodRoot = theirs;
            d->dirty = false;
            d->loadFailed = false;
            d->blank = false;
            return true;
        }
        isOld = d->needsMigration(theirs);
    }

    // Without the stamp, the next start tries the migration again.
    if (!isOld) {
        d->stamp(merged);
    }

    // writeJsonAtomically already logs on failure; leave dirty=true so the
    // next sync() retries. Propagate the failure up so callers can surface
    // a user-visible error if the flush was interactive (save dialog, etc.).
    if (!writeJsonAtomically(d->filePath, merged)) {
        return false;
    }

    // Only now, because the next try can find an old file, and the stamp must
    // not look like a change of this process then.
    d->takeVersionOf(merged);
    d->setBase();
    d->lastGoodRoot = merged;
    d->dirty = false;
    d->loadFailed = false;
    d->blank = false;
    return true;
}

void JsonBackend::setLockTimeout(std::chrono::milliseconds timeout)
{
    using std::chrono::milliseconds;
    d->lockTimeout = std::clamp(timeout, milliseconds::zero(), milliseconds(std::numeric_limits<int>::max()));
}

std::chrono::milliseconds JsonBackend::lockTimeout() const
{
    return d->lockTimeout.value_or(PhosphorFsLoader::FileLock::defaultTimeout());
}

bool JsonBackend::lockTimedOut() const
{
    return d->lockTimedOut;
}

bool JsonBackend::commit()
{
    return flushPending();
}

bool JsonBackend::flushPending()
{
    // A pending debounce timer would fire flushNow() on next timeout; stop
    // it so we don't double-flush (cheap no-op write, but still noise in
    // the log if the second flush races with an external mutation).
    if (d->syncDebounceTimer && d->syncDebounceTimer->isActive()) {
        d->syncDebounceTimer->stop();
    }
    return flushNow();
}

void JsonBackend::setSyncPolicy(SyncPolicy policy, int debounceMs)
{
    // Clamp debounceMs up front so the rest of the logic can assume a
    // positive interval. 0 or negative would fire the timer immediately,
    // defeating the debounce and hammering the disk on every sync().
    if (debounceMs <= 0) {
        debounceMs = 1;
    }
    d->syncDebounceMs = debounceMs;

    if (policy == SyncPolicy::Synchronous) {
        // Flush any in-flight deferred write so a subsequent sync() inherits
        // a clean "no pending deferred state" invariant. Without this, a
        // consumer that flips back to Synchronous mid-write would see the
        // very next sync() commit only the newly-marked dirty state, losing
        // the earlier deferred change entirely.
        if (d->syncPolicy == SyncPolicy::Deferred && d->dirty) {
            flushPending();
        }
        d->syncDebounceTimer.reset();
        d->syncPolicy = SyncPolicy::Synchronous;
        return;
    }

    // Deferred: ensure a timer exists and reflects the current interval.
    // Re-entrant calls (consumer flipping the interval mid-run) just update
    // the existing timer's interval rather than rebuilding it so a pending
    // coalescing window isn't accidentally canceled.
    if (!d->syncDebounceTimer) {
        d->syncDebounceTimer = std::make_unique<QTimer>();
        d->syncDebounceTimer->setSingleShot(true);
        QTimer* timer = d->syncDebounceTimer.get();
        // Context object = the timer itself so the connection auto-
        // disconnects when the timer dies. Capture `this` raw: the timer is
        // owned by Data, Data is owned by JsonBackend, so the JsonBackend
        // outlives the timer by definition — there is no dangling-this
        // window. Still null-check flushNow's preconditions by going
        // through the existing entry point.
        QObject::connect(timer, &QTimer::timeout, timer, [this, timer]() {
            if (!flushNow() && d->lockTimedOut) {
                timer->start(); // sync() returned true, so nobody else tries again.
            }
        });
    }
    d->syncDebounceTimer->setInterval(d->syncDebounceMs);
    d->syncPolicy = SyncPolicy::Deferred;
}

JsonBackend::SyncPolicy JsonBackend::syncPolicy() const
{
    return d->syncPolicy;
}

bool JsonBackend::writeJsonAtomically(const QString& filePath, const QJsonObject& root)
{
    QDir dir = QFileInfo(filePath).absoluteDir();
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        qWarning("PhosphorConfig::JsonBackend: failed to create directory %s", qPrintable(dir.absolutePath()));
        return false;
    }

    // Capture the existing file's permissions before QSaveFile replaces it —
    // QSaveFile's commit() creates a new inode with default umask perms, so
    // a user's `chmod 600 config.json` would silently widen on every save.
    // Re-applied after commit (small race window with default perms during
    // the rename, acceptable for desktop config).
    QFile::Permissions originalPerms;
    bool restorePerms = false;
    if (QFile::exists(filePath)) {
        originalPerms = QFile::permissions(filePath);
        restorePerms = (originalPerms != QFile::Permissions{});
    }

    QSaveFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        qWarning("PhosphorConfig::JsonBackend: failed to open %s for writing: %s", qPrintable(filePath),
                 qPrintable(f.errorString()));
        return false;
    }

    QJsonDocument doc(root);
    const QByteArray payload = doc.toJson(QJsonDocument::Indented);
    const qint64 written = f.write(payload);
    if (written != payload.size()) {
        // Disk-full / I/O error mid-write leaves QSaveFile's staging file
        // truncated. commit() on a partial write would then seal the truncated
        // payload over the user's last-good config. cancelWriting() tells
        // QSaveFile to discard the staging file; the on-disk config stays
        // untouched and the next save() retries against the same known-good
        // state.
        qWarning("PhosphorConfig::JsonBackend: short write to %s (%lld of %lld bytes): %s", qPrintable(filePath),
                 static_cast<long long>(written), static_cast<long long>(payload.size()), qPrintable(f.errorString()));
        f.cancelWriting();
        return false;
    }

    if (!f.commit()) {
        qWarning("PhosphorConfig::JsonBackend: failed to commit write to %s: %s", qPrintable(filePath),
                 qPrintable(f.errorString()));
        return false;
    }

    if (restorePerms && !QFile::setPermissions(filePath, originalPerms)) {
        qWarning("PhosphorConfig::JsonBackend: failed to restore permissions on %s after atomic write",
                 qPrintable(filePath));
        // Don't fail the write — content is on disk and readable; perm
        // restore failure is recoverable by the user.
    }

    return true;
}

void JsonBackend::deleteGroup(const QString& name)
{
    // Refuse to delete while a JsonGroup is alive — the live group holds
    // a reference to the shared root and observing a mid-delete mutation
    // through it would surface inconsistent reads. Symmetric with
    // replaceRoot / reparseConfiguration, which assert the same invariant.
    Q_ASSERT_X(d->activeGroupCount == 0, "PhosphorConfig::JsonBackend::deleteGroup",
               "Cannot deleteGroup while JsonGroup instances are alive");
    if (d->activeGroupCount != 0) {
        qCritical("PhosphorConfig::JsonBackend: refusing deleteGroup('%s') — %d group(s) still active",
                  qPrintable(name), d->activeGroupCount);
        return;
    }
    const auto segments = resolvePath(d->resolver, name, "JsonBackend::deleteGroup");
    if (segments.isEmpty()) {
        qWarning("PhosphorConfig::JsonBackend: ignoring deleteGroup for malformed name '%s'", qPrintable(name));
        return;
    }
    removeAtPath(d->root, segments);
    markDirty();
}

QString JsonBackend::readRootString(const QString& key, const QString& defaultValue) const
{
    const QStringView rootSeg(d->rootGroupName);
    const QJsonObject general = overlaidGroupObjectViews(d->root, d->overlay, &rootSeg, 1);
    return extractJsonString(general, key, defaultValue);
}

// writeRootString / removeRootKey deliberately carry NO active-group guard
// (unlike deleteGroup / replaceRoot / reparseConfiguration): a live JsonGroup
// never caches its object — every read/write re-resolves through
// groupObject() against the shared root — so mutating the rootGroupName
// object cannot leave a group dangling. The guarded operations, by contrast,
// delete or swap whole subtrees a live group may be scoped to.
//
// Note this is NOT a claim that two writers may run concurrently: a second
// live JsonGroup is refused its writes outright (see the JsonGroup
// constructor's single-active-group invariant). The root-key mutators are
// unguarded because of what they touch, not because concurrency is allowed.
void JsonBackend::writeRootString(const QString& key, const QString& value)
{
    QJsonObject general = d->root.value(d->rootGroupName).toObject();
    // Only a real change dirties the backend — mirrors removeRootKey's
    // contains() guard, so a rewrite of an identical value doesn't schedule a
    // pointless flush.
    if (general.value(key) == QJsonValue(value)) {
        return;
    }
    general[key] = value;
    d->root[d->rootGroupName] = general;
    markDirty();
}

void JsonBackend::removeRootKey(const QString& key)
{
    QJsonObject general = d->root.value(d->rootGroupName).toObject();
    if (general.contains(key)) {
        general.remove(key);
        if (general.isEmpty()) {
            d->root.remove(d->rootGroupName);
        } else {
            d->root[d->rootGroupName] = general;
        }
        markDirty();
    }
}

namespace {
/// Depth-limited recursive enumerator for @c JsonBackend::groupList(). Kept
/// as a plain free function (not a @c std::function lambda) so the hot path of
/// a consumer's save that purges stale keys before rewriting doesn't pay a
/// heap allocation per call.
void enumerateDotPathGroups(const QJsonObject& obj, const QString& prefix, int depth, const QSet<QString>& skipRoots,
                            QStringList& out)
{
    if (depth >= MaxDotPathDepth) {
        return;
    }
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        // Reserved keys are filtered at every depth, not just depth 0.
        // A resolver like PerScreenPathResolver owns "PerScreen" as an
        // opaque container — its children ("PerScreen.Autotile.<id>")
        // must not be re-exposed as generic dot-path groups.
        if (skipRoots.contains(it.key())) {
            continue;
        }
        if (it.value().isObject()) {
            const QString path = prefix.isEmpty() ? it.key() : (prefix + QLatin1Char('.') + it.key());
            out.append(path);
            enumerateDotPathGroups(it.value().toObject(), path, depth + 1, skipRoots, out);
        }
    }
}
} // namespace

QStringList JsonBackend::groupList() const
{
    QStringList groups;

    // Reserved root keys (version stamp, the root group, and whatever the
    // resolver owns at the top level) are hidden from the default dot-path
    // enumeration. Resolver-owned keys are its EXCLUSIVE domain: the entire
    // subtree under them is also skipped so descendants don't leak as dot-path
    // groups the Store doesn't know how to purge. Otherwise a blanket
    // deleteGroup on a leaked descendant would recursively wipe
    // resolver-managed data.
    //
    // The root group (see @c rootGroupName) is reserved for the same reason:
    // it is not a group anyone addresses through group() — it is the container
    // writeRootString / readRootString / removeRootKey own — so enumerating it
    // alongside real groups invites a caller sweeping groupList() to delete the
    // ungrouped keys out from under them. Filtering it here rather than in each
    // consumer keeps that from being every consumer's problem to remember.
    QSet<QString> skipRoots;
    if (!d->versionStampKey.isEmpty()) {
        skipRoots.insert(d->versionStampKey);
    }
    if (!d->rootGroupName.isEmpty()) {
        skipRoots.insert(d->rootGroupName);
    }
    if (d->resolver) {
        const QStringList reserved = d->resolver->reservedRootKeys();
        for (const QString& r : reserved) {
            skipRoots.insert(r);
        }
    }

    // A group the overlay alone supplies is as readable as one on disk, so it
    // is enumerated too, merged in exactly as every read sees it.
    const QJsonObject root = d->overlay.isEmpty() ? d->root : mergedOver(d->root, d->overlay);
    enumerateDotPathGroups(root, QString(), 0, skipRoots, groups);

    // Resolver-owned group names.
    if (d->resolver) {
        groups.append(d->resolver->enumerate(root));
    }

    return groups;
}

void JsonBackend::setPathResolver(std::shared_ptr<IGroupPathResolver> resolver)
{
    d->resolver = std::move(resolver);
    ++d->rootVersion;
    ++d->effectiveVersion;
}

std::shared_ptr<IGroupPathResolver> JsonBackend::pathResolver() const
{
    return d->resolver;
}

void JsonBackend::setRootGroupName(const QString& name)
{
    // Warn if the previous root group already carries any writes, since
    // renaming mid-life orphans those keys under the old name on disk.
    if (d->rootGroupName != name && !d->root.value(d->rootGroupName).toObject().isEmpty()) {
        qWarning(
            "PhosphorConfig::JsonBackend: setRootGroupName('%s') called after the previous root group '%s' "
            "already holds keys — existing root-level writes will NOT be migrated.",
            qPrintable(name), qPrintable(d->rootGroupName));
    }
    d->rootGroupName = name;
}

QString JsonBackend::rootGroupName() const
{
    return d->rootGroupName;
}

void JsonBackend::setVersionStamp(const QString& key, int version)
{
    d->versionStampKey = key;
    d->versionStampValue = version;
    d->knewCurrentVersion = d->isCurrent(d->base);
}

std::pair<QString, int> JsonBackend::versionStamp() const
{
    return {d->versionStampKey, d->versionStampValue};
}

void JsonBackend::applyVersionStamp(QJsonObject& root) const
{
    if (!d->needsMigration(d->base)) {
        d->stamp(root);
    }
}

QJsonObject JsonBackend::jsonRootSnapshot() const
{
    return d->root;
}

QString JsonBackend::filePath() const
{
    return d->filePath;
}

void JsonBackend::clearDirty()
{
    d->dirty = false;
}

bool JsonBackend::isDirty() const
{
    return d->dirty;
}

void JsonBackend::replaceRoot(QJsonObject root)
{
    Q_ASSERT_X(d->activeGroupCount == 0, "PhosphorConfig::JsonBackend::replaceRoot",
               "Cannot replaceRoot while JsonGroup instances are alive");
    // Release-build pair, matching reparseConfiguration and deleteGroup:
    // swapping the root under a live JsonGroup view gives it inconsistent
    // reads. Refusing the swap keeps the caller on the pre-replace document.
    if (d->activeGroupCount != 0) {
        qWarning("PhosphorConfig::JsonBackend: replaceRoot called with %d live group view(s) — refusing the swap",
                 d->activeGroupCount);
        return;
    }
    d->root = std::move(root);
    // Dirty, because the document is not what the file holds. The base of
    // the next flush stays the document of the last load or flush (see the
    // header).
    d->dirty = true;
    ++d->rootVersion;
    ++d->effectiveVersion;
    d->storedCache.reset(d->rootVersion);
    d->effectiveCache.reset(d->effectiveVersion);
}

bool JsonBackend::applyMigration(const Schema& schema)
{
    d->lockTimedOut = false;
    // No declared migrations is a valid "nothing to do" — return true so the
    // caller can't distinguish it from "ran but no step applied", matching
    // the IBackend contract that true means "backend supports migrations".
    if (schema.migrations.isEmpty()) {
        return true;
    }
    if (d->notLoaded || (d->loadFailed && !d->overwriteUnreadable)) {
        // Same refusal as flushNow: the root is a stand-in for a file that
        // could not be read, so committing a migrated copy of it would
        // overwrite that file.
        qWarning(
            "PhosphorConfig::JsonBackend::applyMigration: refusing to migrate %s — the last load could not read it",
            qPrintable(d->filePath));
        return false;
    }
    // With an unsaved edit, the document is not read again below. A file that waits for its conversion refuses here.
    if (d->dirty && !d->overwriteUnreadable) {
        QJsonObject current;
        if (d->read(current, "not migrating it") == DiskRead::Unreadable && d->waitsForConversion) {
            d->loadFailed = true;
            return false;
        }
    }
    // A migration rewrites the whole document, so it starts from the file as
    // it is now. Another process can have changed it since the load. A file
    // broken since then is refused, as flushNow refuses it. With an unsaved
    // edit in the document, the document stays, and the migration keeps it.
    // The document changes only when a step applies, so a call that migrates
    // nothing reloads nothing behind the readers of the document.
    //
    // Work against a snapshot so a partial migration (step 3 of 5 fails)
    // never leaves the backend's live root half-transformed. On success the
    // whole snapshot goes into place. On failure the live state keeps the
    // pre-migration shape.
    QByteArray snapshotHash = d->loadedHash;
    auto readSnapshotForMigration = [&]() -> std::optional<QJsonObject> {
        QJsonObject snap = d->root;
        snapshotHash = d->loadedHash;
        // A failed load gets this far only when the backend can overwrite the file.
        if (!d->dirty) {
            QJsonObject current;
            QByteArray currentHash;
            switch (d->read(current, "not migrating it", nullptr, &currentHash)) {
            case DiskRead::Unreadable:
                if (!d->overwriteUnreadable) {
                    d->loadFailed = true;
                    d->blank = false;
                    return std::nullopt;
                }
                break;
            case DiskRead::Missing:
                if (d->loadFailed) {
                    break;
                }
                [[fallthrough]];
            case DiskRead::Ok:
                snap = current;
                snapshotHash = currentHash;
                break;
            case DiskRead::Blank:
                if (!d->overwriteUnreadable) {
                    d->loadFailed = true;
                    d->blank = true;
                    qWarning("PhosphorConfig::JsonBackend::applyMigration: refusing to migrate %s because it is empty",
                             qPrintable(d->filePath));
                    return std::nullopt;
                }
                break;
            }
        }
        return snap;
    };

    // Fast path without taking the lock: if no migration step is pending,
    // return true without creating a sidecar lock file or invoking any
    // migration callback (which keeps read-only directories working when no
    // migration is needed).
    MigrationRunner runner(schema);
    auto probe = readSnapshotForMigration();
    if (!probe) {
        return false;
    }
    if (!runner.hasPendingSteps(*probe)) {
        // No step applies (already at target). If another process migrated the
        // file since this backend loaded it and there are no unsaved edits,
        // adopt the migrated document so subsequent commits match disk's
        // version stamp. When the versions already agree, leave the document
        // untouched.
        const int probeVersion = runner.readVersion(*probe);
        if (!d->dirty && runner.readVersion(d->root) != probeVersion) {
            if (d->activeGroupCount != 0) {
                qWarning(
                    "PhosphorConfig::JsonBackend::applyMigration: not adopting migrated %s because %d group "
                    "view(s) are open",
                    qPrintable(d->filePath), d->activeGroupCount);
                return false;
            }
            replaceRoot(std::move(*probe));
            clearDirty();
            d->lastGoodRoot = d->root;
            d->setBase();
            d->loadedHash = snapshotHash;
            d->loadFailed = false;
            d->blank = false;
        }
        return true;
    }
    // The swap below cannot run under a live group view, so nothing is
    // written while one is open.
    if (d->activeGroupCount != 0) {
        qWarning("PhosphorConfig::JsonBackend::applyMigration: not migrating %s because %d group view(s) are open",
                 qPrintable(d->filePath), d->activeGroupCount);
        return false;
    }

    // Serialize the read, migrate, and atomic write against concurrent writers
    // and re-check under the lock in case another process migrated first.
    const auto lock = PhosphorFsLoader::FileLock::acquire(d->filePath, static_cast<int>(lockTimeout().count()));
    d->lockTimedOut = lock.timedOut();
    if (!lock.isLocked()) {
        qWarning("PhosphorConfig::JsonBackend::applyMigration: failed to acquire lock for %s", qPrintable(d->filePath));
        return false;
    }
    auto lockedSnapshot = readSnapshotForMigration();
    if (!lockedSnapshot) {
        return false;
    }
    QJsonObject snapshot = std::move(*lockedSnapshot);
    const int before = runner.readVersion(snapshot);
    if (runner.hasPendingSteps(snapshot)) {
        runner.runInMemory(snapshot);
    }
    const int after = runner.readVersion(snapshot);
    if (after == before) {
        // Either another process migrated while we waited for the lock, or a
        // step stalled without bumping the version. Adopt snapshot only when
        // disk's pre-run version advanced past d->root so a partial stalled
        // mutation cannot overwrite d->root.
        if (!d->dirty && before != runner.readVersion(d->root)) {
            replaceRoot(std::move(snapshot));
            clearDirty();
            d->lastGoodRoot = d->root;
            d->setBase();
            d->loadedHash = snapshotHash;
            d->loadFailed = false;
            d->blank = false;
        }
        return true;
    }
    // Atomic disk rewrite. If this fails, the backend and the file stay as
    // they were, and the chain runs again from the next Store built over a
    // fresh load. Returning false tells the caller that the migration did not
    // land this call.
    if (!writeJsonAtomically(d->filePath, snapshot)) {
        qWarning(
            "PhosphorConfig::JsonBackend::applyMigration: failed to commit migrated config to %s — backend "
            "continues with the unmigrated on-disk state, and the next start tries again",
            qPrintable(d->filePath));
        return false;
    }
    // Disk and memory both advanced — replaceRoot then clearDirty restores
    // the "in-memory matches disk" invariant without paying a re-read.
    replaceRoot(std::move(snapshot));
    clearDirty();
    d->lastGoodRoot = d->root;
    d->setBase();
    d->loadedHash = snapshotHash;
    d->loadFailed = false;
    d->blank = false;
    return true;
}

} // namespace PhosphorConfig
