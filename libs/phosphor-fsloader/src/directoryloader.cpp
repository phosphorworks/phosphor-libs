// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/DirectoryLoader.h>
#include <PhosphorFsLoader/IScanStrategy.h>

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QLoggingCategory>

#include <algorithm>
#include <utility>

namespace PhosphorFsLoader {

namespace {
Q_LOGGING_CATEGORY(lcLoader, "phosphorfsloader.directoryloader")

/// Return @p key as-is when every character is ASCII non-uppercase, avoiding
/// a heap allocation from QString::toLower() on the common all-lowercase path.
QString foldCaseFast(const QString& key)
{
    const QChar* data = key.constData();
    const qsizetype len = key.size();
    for (qsizetype i = 0; i < len; ++i) {
        const char16_t c = data[i].unicode();
        if (c >= 0x80 || (c >= u'A' && c <= u'Z')) {
            return key.toLower();
        }
    }
    return key;
}
} // namespace

/**
 * @brief JSON-specific scan strategy backing every `DirectoryLoader`.
 *
 * Owns the per-rescan state (tracked entries, sink dispatch, the
 * configurable entry cap) so the loader's public class stays tiny.
 * Defined in the source file rather than the header because no
 * consumer needs the symbol — the loader's public surface is only the
 * sink contract.
 */
class DirectoryLoader::JsonScanStrategy : public IScanStrategy
{
public:
    explicit JsonScanStrategy(IDirectoryLoaderSink& sink)
        : m_sink(&sink)
    {
    }

    QStringList performScan(const QStringList& directoriesInScanOrder) override;

    int registeredCount() const
    {
        return static_cast<int>(m_sortedEntries.size());
    }

    QList<DirectoryLoader::Entry> entries() const
    {
        return m_sortedEntries;
    }

    void setMaxEntries(int cap)
    {
        // Asserted, then defaulted — the same shape as
        // MetadataPackScanStrategy::setMaxEntries, for the same reason.
        // Clamping a negative cap to zero would not make it safe: `filesConsidered
        // >= m_maxEntries` is int-to-int here, so a negative cap trips on the
        // first file and mass-unregisters every tracked key. Falling back to the
        // default costs the caller its setting instead of costing the registry
        // its contents. Zero is a different case and IS honored: "admit
        // nothing" is a coherent thing to ask for, where "admit fewer than
        // nothing" is a caller bug.
        Q_ASSERT_X(cap >= 0, "DirectoryLoader::JsonScanStrategy::setMaxEntries", "cap must be non-negative");
        m_maxEntries = cap >= 0 ? cap : DirectoryLoader::kMaxEntries;
    }

private:
    IDirectoryLoaderSink* m_sink = nullptr;
    QList<DirectoryLoader::Entry> m_sortedEntries; ///< sorted by key for O(1) CoW entries()
    QHash<QString, qsizetype> m_indexByKey; ///< key -> index in m_sortedEntries
    int m_maxEntries = DirectoryLoader::kMaxEntries;
};

QStringList DirectoryLoader::JsonScanStrategy::performScan(const QStringList& directoriesInScanOrder)
{
    // Build the fresh set in REVERSE scan order — first-wins semantics.
    // Single dense ParsedEntry list indexed by key avoids dual QHash inserts,
    // double shadow lookups, and copying ParsedEntry values out of a QHash.
    QList<ParsedEntry> freshParsed;
    QHash<QString, qsizetype> freshIndexByKey;
    if (!m_sortedEntries.isEmpty()) {
        freshParsed.reserve(m_sortedEntries.size());
        freshIndexByKey.reserve(m_sortedEntries.size());
    }
    // Refused files (oversized, unparseable, empty key, or intra-directory
    // duplicate) still receive per-file watches so an in-place fix triggers a
    // rescan. Cross-directory shadowed files are excluded.
    QStringList refusedPaths;

    bool capTripped = false;
    int filesConsidered = 0;

    for (auto dirIt = directoriesInScanOrder.crbegin(); dirIt != directoriesInScanOrder.crend(); ++dirIt) {
        const QString& directory = *dirIt;
        if (capTripped) {
            break;
        }
        QDir dir(directory);
        if (!dir.exists()) {
            qCDebug(lcLoader) << "rescan: directory does not exist (yet?)" << directory;
            continue;
        }
        // Sort names for deterministic duplicate resolution. Symlinks are
        // followed deliberately because JSON data files are bounded value types
        // and users commonly symlink them from dotfiles repositories.
        const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
        // Intra-directory collision keys are case-folded so case-insensitive
        // and case-sensitive filesystems warn identically. Cross-directory
        // layering uses raw keys so legitimate overrides stay distinct.
        QHash<QString, QString> keysInThisDir;
        keysInThisDir.reserve(files.size());

        for (const QString& file : files) {
            if (filesConsidered >= m_maxEntries) {
                capTripped = true;
                break;
            }
            ++filesConsidered;

            const QString fullPath = dir.absoluteFilePath(file);
            // Stat-side size cap before invoking the sink. Any descriptor-side
            // read bound belongs to the sink that opens the file.
            const QFileInfo fileInfo(fullPath);
            if (fileInfo.size() > DirectoryLoader::kMaxFileBytes) {
                qCWarning(lcLoader) << "Skipping oversized file" << fullPath << "(" << fileInfo.size() << "bytes, cap"
                                    << DirectoryLoader::kMaxFileBytes << ")";
                refusedPaths.append(fullPath);
                continue;
            }

            auto parsed = m_sink->parseFile(fullPath);
            if (!parsed) {
                refusedPaths.append(fullPath);
                continue;
            }
            const QString key = parsed->key;
            if (key.isEmpty()) {
                qCWarning(lcLoader) << "parseFile returned entry with empty key from" << fullPath
                                    << "— sinks must set ParsedEntry::key";
                refusedPaths.append(fullPath);
                continue;
            }

            const QString foldedKey = foldCaseFast(key);
            if (auto winnerIt = keysInThisDir.constFind(foldedKey); winnerIt != keysInThisDir.constEnd()) {
                qCWarning(lcLoader).nospace()
                    << "Duplicate key '" << key << "' within directory " << directory << " — kept '" << winnerIt.value()
                    << "', ignored '" << fullPath << "' (winner is alphabetically first)";
                refusedPaths.append(fullPath);
                continue;
            }
            keysInThisDir.insert(foldedKey, fullPath);

            // Cross-directory: first-wins (user-first reverse scan). Record the
            // first shadowed lower-priority path directly on the winning entry.
            if (const auto existing = freshIndexByKey.constFind(key); existing != freshIndexByKey.constEnd()) {
                ParsedEntry& winner = freshParsed[existing.value()];
                if (winner.systemSourcePath.isEmpty()) {
                    winner.systemSourcePath = parsed->sourcePath;
                }
                continue;
            }

            const qsizetype idx = freshParsed.size();
            freshIndexByKey.insert(key, idx);
            freshParsed.append(std::move(*parsed));
        }
    }

    if (capTripped) {
        // Carry prior systemSourcePath forward when the entry cap stopped
        // before scanning lower-priority directories.
        for (ParsedEntry& parsed : freshParsed) {
            if (!parsed.systemSourcePath.isEmpty()) {
                continue;
            }
            const auto prior = m_indexByKey.constFind(parsed.key);
            if (prior == m_indexByKey.constEnd()) {
                continue;
            }
            const QString& priorShadow = m_sortedEntries.at(prior.value()).systemSourcePath;
            if (!priorShadow.isEmpty()) {
                parsed.systemSourcePath = priorShadow;
            }
        }
        qCWarning(lcLoader).nospace()
            << "DirectoryLoader: reached entry cap (" << m_maxEntries
            << ") — later files skipped to protect the GUI thread. Raise kMaxEntries or prune the watched directories.";
    }

    // Sort by key once for stable commit order and cached entries() snapshots.
    std::sort(freshParsed.begin(), freshParsed.end(), [](const ParsedEntry& a, const ParsedEntry& b) {
        return a.key < b.key;
    });

    // Diff against the previous tracked set.
    QStringList removedKeys;
    for (const Entry& priorEntry : std::as_const(m_sortedEntries)) {
        if (!freshIndexByKey.contains(priorEntry.key)) {
            removedKeys.append(priorEntry.key);
        }
    }

    QList<Entry> nextEntries;
    nextEntries.reserve(freshParsed.size());
    QHash<QString, qsizetype> nextIndexByKey;
    nextIndexByKey.reserve(freshParsed.size());
    QStringList desiredFileWatches;
    desiredFileWatches.reserve(freshParsed.size() + refusedPaths.size());
    for (qsizetype i = 0; i < freshParsed.size(); ++i) {
        const ParsedEntry& p = freshParsed.at(i);
        nextIndexByKey.insert(p.key, i);
        nextEntries.append(Entry{p.key, p.sourcePath, p.systemSourcePath});
        desiredFileWatches.append(p.sourcePath);
    }

    m_sortedEntries = std::move(nextEntries);
    m_indexByKey = std::move(nextIndexByKey);

    // Hand the batch to the sink — single call, so the sink can emit
    // one bulk-reload signal on its registry instead of N per-key
    // signals.
    m_sink->commitBatch(removedKeys, freshParsed);

    desiredFileWatches.append(refusedPaths);
    std::sort(desiredFileWatches.begin(), desiredFileWatches.end());
    return desiredFileWatches;
}

// ─── DirectoryLoader ────────────────────────────────────────────────────────

DirectoryLoader::DirectoryLoader(IDirectoryLoaderSink& sink, QObject* parent)
    : QObject(parent)
    , m_strategy(std::make_unique<JsonScanStrategy>(sink))
    , m_watcher(std::make_unique<WatchedDirectorySet>(*m_strategy, this))
{
    // Forward the base's rescan signal to the loader's public
    // `entriesChanged` so existing consumers keep working without changes.
    connect(m_watcher.get(), &WatchedDirectorySet::rescanCompleted, this, &DirectoryLoader::entriesChanged);
}

DirectoryLoader::~DirectoryLoader() = default;

int DirectoryLoader::loadFromDirectory(const QString& directory, LiveReload liveReload)
{
    return loadFromDirectories(QStringList{directory}, liveReload, RegistrationOrder::LowestPriorityFirst);
}

int DirectoryLoader::loadFromDirectories(const QStringList& directories, LiveReload liveReload, RegistrationOrder order)
{
    m_watcher->registerDirectories(directories, liveReload, order);
    return m_strategy->registeredCount();
}

void DirectoryLoader::requestRescan()
{
    m_watcher->requestRescan();
}

void DirectoryLoader::rescanNow()
{
    m_watcher->rescanNow();
}

int DirectoryLoader::registeredCount() const
{
    return m_strategy->registeredCount();
}

QList<DirectoryLoader::Entry> DirectoryLoader::entries() const
{
    return m_strategy->entries();
}

void DirectoryLoader::setDebounceIntervalForTest(int ms)
{
    m_watcher->setDebounceIntervalForTest(ms);
}

void DirectoryLoader::setMaxEntriesForTest(int cap)
{
    m_strategy->setMaxEntries(cap);
}

QString DirectoryLoader::watchedAncestorForTest(const QString& target) const
{
    return m_watcher->watchedAncestorForTest(target);
}

bool DirectoryLoader::hasParentWatchForTest(const QString& path) const
{
    return m_watcher->hasParentWatchForTest(path);
}

} // namespace PhosphorFsLoader
