// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/RuleStore.h>

#include <PhosphorFsLoader/FileLock.h>

#include "ruleentries.h"
#include "rulelogging.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <iterator>
#include <utility>

namespace PhosphorRules {

namespace {

constexpr QLatin1StringView kKeyVersion{"_version"};
constexpr QLatin1StringView kKeyRules{"rules"};

/// Matches RuleSet::loadFromFile's upper bound so corrupt or hostile files are
/// rejected before reading into memory.
constexpr qint64 kMaxFileBytes = 8 * 1024 * 1024;

enum class DiskRead {
    Missing,
    Ok,
    Blank,
    Unreadable,
};

DiskRead readRulesDocument(const QString& path, QJsonObject& outRoot, QList<RuleEntry>& outEntries)
{
    QFile file(path);
    if (!file.exists()) {
        return DiskRead::Missing;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcRule) << "RuleStore: cannot open" << path << file.errorString();
        return DiskRead::Unreadable;
    }
    if (file.size() > kMaxFileBytes) {
        qCWarning(lcRule) << "RuleStore: file exceeds the" << kMaxFileBytes << "byte cap, refusing to load:" << path
                          << "size:" << file.size();
        return DiskRead::Unreadable;
    }
    const QByteArray bytes = file.readAll();
    file.close();

    if (bytes.trimmed().isEmpty()) {
        return DiskRead::Blank;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lcRule) << "RuleStore: malformed JSON in" << path << err.errorString();
        return DiskRead::Unreadable;
    }

    const QJsonObject rootObj = doc.object();
    if (const QString mistake = documentMistake(rootObj); !mistake.isEmpty()) {
        qCWarning(lcRule).noquote() << "RuleStore: refusing" << path << ":" << mistake;
        return DiskRead::Unreadable;
    }

    outRoot = rootObj;
    outEntries = readRuleEntries(rootObj.value(kKeyRules).toArray());
    return DiskRead::Ok;
}

const Rule* findRule(const QList<Rule>& rules, const QUuid& id)
{
    const auto it = std::ranges::find(rules, id, &Rule::id);
    return it == rules.cend() ? nullptr : &*it;
}

/// The rules of a file. An entry with a mistake has its version of @p before,
/// or none.
struct FileRules
{
    QList<Rule> rules;
    /// The index of the entries whose rule comes from before, by their id.
    QHash<QUuid, qsizetype> kept;

    bool keeps(const QUuid& id, qsizetype index) const
    {
        return kept.value(id, -1) == index;
    }
};

FileRules rulesOfFile(const QList<RuleEntry>& entries, const QList<Rule>& before)
{
    QSet<QUuid> used;
    for (const RuleEntry& entry : entries) {
        if (entry.rule) {
            used.insert(entry.id);
        }
    }
    FileRules result;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const RuleEntry& entry = entries.at(i);
        if (entry.rule) {
            result.rules.append(*entry.rule);
            continue;
        }
        const Rule* const old = entry.id.isNull() || used.contains(entry.id) ? nullptr : findRule(before, entry.id);
        // The version from before can be from a time when this process did not
        // know the action yet, so that nothing checked it.
        if (old && Rule::parse(old->toJson())) {
            used.insert(entry.id);
            result.rules.append(*old);
            result.kept.insert(entry.id, i);
        }
    }
    return result;
}

QList<RuleMistake> mistakesOf(const QList<RuleEntry>& entries, const FileRules& file)
{
    QList<RuleMistake> mistakes;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const RuleEntry& entry = entries.at(i);
        if (!entry.rule) {
            mistakes.append({.reason = entry.mistake, .keepsRule = file.keeps(entry.id, i), .source = entry.source});
        }
    }
    return mistakes;
}

/// The list for the file: @p merged, and each entry with a mistake as the user
/// wrote it. The program replaces such an entry when it changed the rule from
/// the version in @p base, and drops it when it removed the rule.
QJsonArray entriesForFile(const QList<Rule>& merged, const QList<RuleEntry>& entries, const FileRules& file,
                          const QList<Rule>& base, const QList<Rule>& ours)
{
    struct Item
    {
        QUuid id;
        // The index of an entry that no rule in memory has.
        qsizetype entry = -1;
        QJsonValue value;
    };
    QList<Item> items;
    items.reserve(merged.size());
    for (const Rule& rule : merged) {
        const Rule* const old = file.kept.contains(rule.id) ? findRule(file.rules, rule.id) : nullptr;
        items.append({.id = rule.id,
                      .value = old && *old == rule ? entries.at(file.kept.value(rule.id)).source : rule.toJson()});
    }
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const RuleEntry& entry = entries.at(i);
        if (entry.rule || file.keeps(entry.id, i)) {
            continue;
        }
        if (!entry.id.isNull()) {
            // A rule can be absent because the store refused it: this process
            // knows its action only since a later registration. The user did not
            // remove that one. A removal of such a rule before the next load
            // leaves the entry too, as nothing tells the two apart here.
            const Rule* const old = findRule(base, entry.id);
            const bool isRemoved = old && !findRule(ours, entry.id) && Rule::parse(old->toJson());
            // Another entry of the file has the rule. Else the program made it.
            const bool isInFile = findRule(file.rules, entry.id);
            if (isRemoved || (!isInFile && findRule(merged, entry.id))) {
                continue;
            }
        }
        // After the entry that it follows in the file.
        qsizetype at = 0;
        for (qsizetype before = i - 1; before >= 0 && at == 0; --before) {
            const RuleEntry& neighbor = entries.at(before);
            // Only this entry stands for the rule. Another one with its id has an item of its own.
            const bool hasRule = neighbor.rule || file.keeps(neighbor.id, before);
            const auto it = std::ranges::find_if(items, [&](const Item& item) {
                return hasRule ? item.entry < 0 && item.id == neighbor.id : item.entry == before;
            });
            if (it != items.end()) {
                at = std::distance(items.begin(), it) + 1;
            }
        }
        items.insert(at, {.id = entry.id, .entry = i, .value = entry.source});
    }
    QJsonArray result;
    for (const Item& item : std::as_const(items)) {
        result.append(item.value);
    }
    return result;
}

bool writeRulesAtomically(const QString& path, const QJsonObject& root)
{
    const QDir dir = QFileInfo(path).absoluteDir();
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        qCWarning(lcRule) << "RuleStore: failed to create directory" << dir.absolutePath();
        return false;
    }

    QFile::Permissions originalPerms;
    bool restorePerms = false;
    if (QFile::exists(path)) {
        originalPerms = QFile::permissions(path);
        restorePerms = (originalPerms != QFile::Permissions{});
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        qCWarning(lcRule) << "RuleStore: cannot open file for writing:" << path << file.errorString();
        return false;
    }

    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size()) {
        qCWarning(lcRule) << "RuleStore: write failed:" << path << file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        qCWarning(lcRule) << "RuleStore: commit failed:" << path << file.errorString();
        return false;
    }

    if (restorePerms && !QFile::setPermissions(path, originalPerms)) {
        qCWarning(lcRule) << "RuleStore: failed to restore permissions on" << path;
    }
    return true;
}

/// Field-level 3-way merge when both @p ours and @p theirs modified the same
/// rule ID relative to @p base. Each field keeps @p ours when @p ours changed
/// it from @p base (ours wins on same-field conflict), and preserves @p theirs
/// otherwise (such as a concurrent desktop renumber or screen rename in match
/// or actions while another writer edited name, enabled, or priority).
Rule mergeRuleFields(const Rule& base, const Rule& ours, const Rule& theirs)
{
    Rule merged = theirs;
    merged.id = ours.id;
    if (ours.name != base.name) {
        merged.name = ours.name;
    }
    if (ours.enabled != base.enabled) {
        merged.enabled = ours.enabled;
    }
    if (ours.priority != base.priority) {
        merged.priority = ours.priority;
    }
    if (ours.match != base.match) {
        merged.match = ours.match;
    }
    if (ours.actions != base.actions) {
        merged.actions = ours.actions;
    }
    if (ours.managed != base.managed) {
        merged.managed = ours.managed;
    }
    return merged;
}

/// 3-way merge by rule ID (and by rule field on same-ID edits) between @p base
/// (rules as of last load/save), @p ours (local rules in this store), and
/// @p theirs (current rules on disk).
///
/// Semantics:
///   - Rules added by @p theirs (not in @p base, not in @p ours) are kept.
///   - Rules modified only by @p theirs keep @p theirs.
///   - Rules deleted by @p theirs and untouched by @p ours stay deleted.
///   - Rules modified only by @p ours take @p ours.
///   - Rules modified by both @p ours and @p theirs merge field by field, with
///     @p ours winning only on fields changed by both sides.
///   - A deletion in @p ours removes an ID only when that ID existed in @p base.
///
/// Ordering:
///   - If @p ours reordered common rules relative to @p base, preserve @p ours'
///     order first and append rules added by @p theirs in @p theirs' order.
///   - Otherwise preserve @p theirs' order (keeping any external reorder and
///     the relative positions of external additions) and append rules added or
///     revived by @p ours in @p ours' order.
QList<Rule> mergeRules(const QList<Rule>& base, const QList<Rule>& ours, const QList<Rule>& theirs)
{
    if (theirs == base) {
        return ours;
    }

    QHash<QUuid, int> baseIndex;
    baseIndex.reserve(base.size());
    for (int i = 0; i < base.size(); ++i) {
        baseIndex.insert(base.at(i).id, i);
    }

    QHash<QUuid, int> oursIndex;
    oursIndex.reserve(ours.size());
    for (int i = 0; i < ours.size(); ++i) {
        oursIndex.insert(ours.at(i).id, i);
    }

    QHash<QUuid, int> theirsIndex;
    theirsIndex.reserve(theirs.size());
    for (int i = 0; i < theirs.size(); ++i) {
        theirsIndex.insert(theirs.at(i).id, i);
    }

    QHash<QUuid, Rule> resolved;
    resolved.reserve(ours.size() + theirs.size());

    for (const Rule& ourRule : ours) {
        const auto baseIt = baseIndex.constFind(ourRule.id);
        const auto theirsIt = theirsIndex.constFind(ourRule.id);
        if (baseIt == baseIndex.constEnd()) {
            // Added by ours (ours wins if theirs also added the same ID).
            resolved.insert(ourRule.id, ourRule);
            continue;
        }
        const Rule& baseRule = base.at(*baseIt);
        const bool oursModified = (ourRule != baseRule);
        if (!oursModified) {
            // Untouched by ours: keep theirs if present, respect delete if absent.
            if (theirsIt != theirsIndex.constEnd()) {
                resolved.insert(ourRule.id, theirs.at(*theirsIt));
            }
            continue;
        }
        if (theirsIt == theirsIndex.constEnd()) {
            // Modified by ours while deleted by theirs: keep our edited rule.
            resolved.insert(ourRule.id, ourRule);
            continue;
        }
        const Rule& theirRule = theirs.at(*theirsIt);
        if (theirRule == baseRule) {
            // Modified only by ours.
            resolved.insert(ourRule.id, ourRule);
        } else {
            // Modified by both sides: merge field by field.
            resolved.insert(ourRule.id, mergeRuleFields(baseRule, ourRule, theirRule));
        }
    }

    for (const Rule& theirRule : theirs) {
        if (!baseIndex.contains(theirRule.id) && !oursIndex.contains(theirRule.id)) {
            // Added by theirs -> preserve.
            resolved.insert(theirRule.id, theirRule);
        }
        // If present in base and absent from ours: deleted by ours -> stay deleted.
    }

    // Detect whether either side explicitly reordered surviving common rules,
    // or whether ours inserted a newly added rule before a surviving common rule.
    QList<QUuid> baseOursCommon;
    baseOursCommon.reserve(base.size());
    QList<QUuid> baseTheirsCommon;
    baseTheirsCommon.reserve(base.size());
    for (const Rule& r : base) {
        if (oursIndex.contains(r.id)) {
            baseOursCommon.append(r.id);
        }
        if (theirsIndex.contains(r.id)) {
            baseTheirsCommon.append(r.id);
        }
    }
    QList<QUuid> oursCommon;
    oursCommon.reserve(ours.size());
    bool seenNewInOurs = false;
    bool oursInsertedNonTrailing = false;
    for (const Rule& r : ours) {
        if (baseIndex.contains(r.id)) {
            oursCommon.append(r.id);
            if (seenNewInOurs && resolved.contains(r.id)) {
                oursInsertedNonTrailing = true;
            }
        } else if (resolved.contains(r.id)) {
            seenNewInOurs = true;
        }
    }
    QList<QUuid> theirsCommon;
    theirsCommon.reserve(theirs.size());
    for (const Rule& r : theirs) {
        if (baseIndex.contains(r.id)) {
            theirsCommon.append(r.id);
        }
    }
    const bool oursReordered = (oursCommon != baseOursCommon);
    const bool theirsReordered = (theirsCommon != baseTheirsCommon);

    QList<Rule> merged;
    merged.reserve(resolved.size());
    QSet<QUuid> emitted;
    emitted.reserve(resolved.size());

    auto appendFrom = [&](const QList<Rule>& orderSource) {
        for (const Rule& r : orderSource) {
            if (emitted.contains(r.id)) {
                continue;
            }
            const auto it = resolved.constFind(r.id);
            if (it != resolved.constEnd()) {
                merged.append(*it);
                emitted.insert(r.id);
            }
        }
    };

    if (oursReordered || (!theirsReordered && oursInsertedNonTrailing)) {
        appendFrom(ours);
        appendFrom(theirs);
    } else {
        appendFrom(theirs);
        appendFrom(ours);
    }

    return merged;
}

} // namespace

RuleStore::RuleStore(const QString& filePath, QObject* parent)
    : QObject(parent)
    , m_filePath(filePath)
{
    // Q_ASSERT_X catches misuse in debug builds, but Q_ASSERT_X compiles out
    // in release. A release-build caller passing an empty path would
    // otherwise silently drift through: `QFile::exists("")` returns false
    // so `load()` becomes a no-op, every `save()` writes to an unwritable
    // path. Flag the misconfiguration loudly so packagers / embedders see
    // it in journalctl. The store still constructs — caller may swap the
    // path through a future setter, and a hard return here would change
    // the QObject construction contract.
    Q_ASSERT_X(!m_filePath.isEmpty(), "RuleStore", "filePath is required — the library never derives config locations");
    if (m_filePath.isEmpty()) {
        qCCritical(lcRule) << "RuleStore: constructed with empty filePath — load() and save() will be no-ops"
                           << "until the path is corrected. The library never derives config locations; callers"
                           << "must pass an absolute path.";
        return;
    }
    // Relative paths resolve against the process CWD, which can change via
    // chdir(); the resulting save() location would silently move with the
    // process. The header doc says "absolute path" — flag the misuse loudly
    // so the caller hears about it on the first construction rather than
    // discovering it later when a config write lands in the wrong tree.
    if (!QFileInfo(m_filePath).isAbsolute()) {
        qCWarning(lcRule) << "RuleStore: filePath" << m_filePath
                          << "is relative — load() / save() will resolve against the process CWD"
                          << "which may change at runtime. Pass an absolute path.";
    }
    // QSaveFile needs the parent directory to exist. The path is fixed for the
    // store's lifetime, so create the directory once here rather than on every
    // mutating save().
    const QString parentDir = QFileInfo(m_filePath).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        // Not fatal — load() still works for an existing file and a later
        // save() will report its own failure — but a failed mkpath almost
        // always means every save() will fail, so surface it now.
        qCWarning(lcRule) << "RuleStore: failed to create config directory" << parentDir << "— saves may fail";
    }
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, [this] {
        if (!maySave()) {
            m_retryTimer.start(); // The rules still wait.
            return;
        }
        const auto saveWithoutWait = [this] {
            const PhosphorFsLoader::FileLock::ScopedTimeout noWait(std::chrono::milliseconds::zero());
            return save();
        };
        if (saveWithoutWait()) {
            load();
        }
    });
    load();
}

void RuleStore::load()
{
    if (m_filePath.isEmpty()) {
        return;
    }
    if (!maySave() && m_hasHeldRules) {
        return;
    }
    // The save keeps what the other program wrote, and this reads it then. The condition can keep the rules out of the
    // file since they wait.
    if (!savePending() && (m_lockTimedOut || m_hasHeldRules)) {
        return;
    }
    m_hasHeldRules = false;

    QJsonObject rawRoot;
    QList<RuleEntry> entries;
    const DiskRead read = readRulesDocument(m_filePath, rawRoot, entries);
    m_blankFile = (read == DiskRead::Blank);

    RuleSet candidate;
    switch (read) {
    case DiskRead::Missing:
        m_mistakes.clear();
        if (!m_ruleSet.isEmpty() || !m_baseRules.isEmpty()) {
            // A temporarily missing file on reload (for example a non-atomic
            // replace window) must not wipe an already-loaded rule set. Clear
            // any prior loadFailed flag so deleting a corrupt file un-wedges
            // subsequent saves.
            m_loadFailed = false;
            m_blankFile = false;
            m_persisted = false;
            qCWarning(lcRule) << "RuleStore:" << m_filePath << "is missing, keeping the prior in-memory rule set"
                              << "(count:" << m_ruleSet.count() << ")";
            return;
        }
        // A missing file on an empty store is a fresh install, not an error.
        // The candidate stays empty.
        m_loadFailed = false;
        m_baseRules.clear();
        qCInfo(lcRule) << "RuleStore: no" << m_filePath << ", starting with an empty rule set";
        break;
    case DiskRead::Unreadable:
        // Malformed file, version mismatch, size-cap rejection, or transient
        // read failure. Preserve the in-memory set and block destructive saves
        // until a subsequent load reads a valid file.
        m_loadFailed = true;
        m_persisted = false;
        qCCritical(lcRule) << "RuleStore: failed to load" << m_filePath
                           << ", keeping the prior in-memory rule set (count:" << m_ruleSet.count()
                           << ", revision:" << m_ruleSet.revision() << ") and refusing writes until repaired.";
        return;
    case DiskRead::Blank:
        // An editor that saves in place empties the file before it writes, and
        // a crash can leave it empty. Another process can still run with the
        // rules of before, so an empty file refuses saves also when this store
        // read no rules yet.
        m_loadFailed = true;
        m_persisted = false;
        qCWarning(lcRule) << "RuleStore:" << m_filePath
                          << "is empty, keeping the prior rule set (count:" << m_ruleSet.count()
                          << ") and refusing writes until valid JSON returns.";
        return;
    case DiskRead::Ok:
        m_loadFailed = false;
        for (const RuleEntry& entry : std::as_const(entries)) {
            if (entry.rule) {
                logValidationIssues(*entry.rule);
            } else {
                qCWarning(lcRule).noquote() << "RuleStore: a mistake in" << m_filePath << ":" << entry.mistake;
            }
        }
        // The version from before is the one of the last load or save. Memory can
        // have a change that no save wrote.
        {
            const FileRules file = rulesOfFile(entries, m_baseRules);
            m_mistakes = mistakesOf(entries, file);
            m_baseRules = file.rules;
        }
        candidate.setRules(m_baseRules);
        qCInfo(lcRule) << "RuleStore: loaded" << candidate.count() << "rules from" << m_filePath;
        break;
    }

    m_persisted = true;
    if (candidate == m_ruleSet) {
        // An idempotent re-load does not emit, unless the last emission said
        // that the file does not have these rules.
        if (!m_announcedPersisted) {
            announce(true);
        }
        return;
    }
    // Apply the loaded list through the live `setRules` so the store's
    // monotonic revision counter advances past its prior peak. A move-
    // assignment would adopt the candidate's freshly-loaded revision
    // (`fromJson` starts a loaded set at revision 0), regressing the
    // store's counter — RuleEvaluator caches keyed `(windowId, revision)`
    // would re-hit on the next mutation that cycles the counter back to
    // a previously-used value and return stale ResolvedActions.
    m_ruleSet.setRules(candidate.rules());
    // Load reflects the on-disk state — the in-memory set is by definition
    // already "persisted" from this side, so the flag is unconditionally true.
    announce(true);
}

void RuleStore::announce(bool persisted)
{
    m_announcedPersisted = persisted;
    Q_EMIT rulesChanged(persisted);
}

void RuleStore::setSaveCondition(std::function<bool()> condition)
{
    m_saveCondition = std::move(condition);
}

bool RuleStore::maySave() const
{
    return !m_saveCondition || m_saveCondition();
}

void RuleStore::setRetryInterval(std::chrono::milliseconds interval)
{
    m_retryTimer.setInterval(interval);
    if (interval <= std::chrono::milliseconds::zero()) {
        m_retryTimer.stop();
    }
}

bool RuleStore::savePending()
{
    return !m_retryTimer.isActive() || save();
}

bool RuleStore::save()
{
    m_hasHeldRules = !maySave();
    m_persisted = writeRules(m_ruleSet.rules());
    // Rules that wait for the lock still wait when the condition keeps them out of the file meanwhile.
    const bool isWaiting = m_lockTimedOut || (m_hasHeldRules && m_retryTimer.isActive());
    if (isWaiting && m_retryTimer.intervalAsDuration() > std::chrono::milliseconds::zero()) {
        m_retryTimer.start();
    } else {
        m_retryTimer.stop();
    }
    return m_persisted;
}

bool RuleStore::saveUnchanged()
{
    if (m_persisted) {
        // The file can be broken, empty or gone since the last load or save.
        QJsonObject root;
        QList<RuleEntry> stored;
        const DiskRead read = readRulesDocument(m_filePath, root, stored);
        m_persisted = read == DiskRead::Ok || (read == DiskRead::Missing && m_ruleSet.isEmpty());
    }
    if (!m_persisted && !save()) {
        return false;
    }
    if (!m_announcedPersisted) {
        announce(true);
    }
    return true;
}

bool RuleStore::writeRules(const QList<Rule>& rules)
{
    m_lockTimedOut = false;
    if (m_filePath.isEmpty()) {
        return false;
    }
    if (!maySave()) {
        qCWarning(lcRule) << "RuleStore: not writing" << m_filePath << "yet, because its conversion is still due";
        return false;
    }
    if (m_loadFailed) {
        qCWarning(lcRule) << "RuleStore: refusing to overwrite" << m_filePath
                          << "because the last load found an unreadable or truncated file";
        return false;
    }

    // Serialize read -> 3-way ID merge -> atomic write across concurrent
    // writers using the shared advisory file lock.
    const auto lock = PhosphorFsLoader::FileLock::acquire(m_filePath);
    m_lockTimedOut = lock.timedOut();
    if (!lock.isLocked()) {
        qCWarning(lcRule) << "RuleStore: failed to acquire lock for" << m_filePath;
        return false;
    }

    QJsonObject diskRoot;
    QList<RuleEntry> diskEntries;
    const DiskRead read = readRulesDocument(m_filePath, diskRoot, diskEntries);
    if (read == DiskRead::Unreadable) {
        m_loadFailed = true;
        m_persisted = false;
        m_blankFile = false;
        qCWarning(lcRule) << "RuleStore: refusing to overwrite unreadable" << m_filePath;
        return false;
    }
    if (read == DiskRead::Blank) {
        m_loadFailed = true;
        m_persisted = false;
        m_blankFile = true;
        qCWarning(lcRule) << "RuleStore: refusing to overwrite truncated" << m_filePath;
        return false;
    }

    const FileRules disk = rulesOfFile(diskEntries, m_baseRules);
    const QList<Rule> merged = (read == DiskRead::Ok) ? mergeRules(m_baseRules, rules, disk.rules) : rules;

    // Preserve any unknown top-level JSON fields from disk while rewriting the
    // canonical `_version` and `rules` entries.
    QJsonObject outRoot = (read == DiskRead::Ok) ? diskRoot : QJsonObject{};
    outRoot.insert(kKeyVersion, RuleSet::SchemaVersion);
    const QJsonArray outRules = entriesForFile(merged, diskEntries, disk, m_baseRules, rules);
    outRoot.insert(kKeyRules, outRules);

    if (!writeRulesAtomically(m_filePath, outRoot)) {
        qCWarning(lcRule) << "RuleStore: failed to save" << m_filePath;
        return false;
    }

    // Advance the merge baseline to the rules of this store, without the ones
    // that the merge took from the file, so subsequent saves before a reload
    // still preserve concurrent disk entries.
    m_baseRules = rules;
    const QList<RuleEntry> written = readRuleEntries(outRules);
    m_mistakes = mistakesOf(written, rulesOfFile(written, m_baseRules));
    m_writtenDocument = outRoot;
    m_blankFile = false;
    qCDebug(lcRule) << "RuleStore: saved" << merged.size() << "rules to" << m_filePath;
    return true;
}

std::expected<QList<RuleMistake>, QString> RuleStore::mistakesIn(const QJsonObject& document) const
{
    if (const QString refusal = documentMistake(document); !refusal.isEmpty()) {
        return std::unexpected(refusal);
    }
    const QList<RuleEntry> entries = readRuleEntries(document.value(QLatin1StringView("rules")).toArray());
    return mistakesOf(entries, rulesOfFile(entries, m_baseRules));
}

QJsonObject RuleStore::takeWrittenDocument()
{
    return std::exchange(m_writtenDocument, {});
}

bool RuleStore::setAllRules(const QList<Rule>& rules)
{
    // Build a throw-away candidate first so the no-op fast path can compare
    // against the POST-validation shape (setRules drops invalid + duplicate
    // ids; an unsanitized list could differ from the live store on paper
    // yet collapse to the same set after validation).
    RuleSet candidate;
    candidate.setRules(rules);
    if (candidate == m_ruleSet) {
        // The same rules can come again after a refused save.
        return saveUnchanged();
    }
    // Mutate the live store in place rather than move-assigning the candidate.
    // A move-assignment would reset `m_ruleSet.revision()` to the candidate's
    // freshly-bumped value (1 after a single setRules call), regressing the
    // store's monotonic counter. RuleEvaluator's match cache and
    // priority-order index are keyed `(windowId, revision)` and
    // `(revision, rules.size())` — a stale (windowId, 1) cache entry that
    // happens to predate the regression would re-hit when the counter
    // cycles back to its prior values, returning a non-current
    // ResolvedActions for the same window. Calling the live `setRules` on
    // the existing instance bumps its own revision past the prior peak.
    m_ruleSet.setRules(candidate.rules());
    const bool persisted = save();
    announce(persisted);
    return persisted;
}

bool RuleStore::commitAllRules(const QList<Rule>& rules)
{
    RuleSet candidate;
    candidate.setRules(rules);
    if (candidate == m_ruleSet) {
        return saveUnchanged();
    }
    if (!writeRules(candidate.rules())) {
        return false;
    }
    m_retryTimer.stop();
    m_persisted = true;
    // Not a move-assignment, as in setAllRules().
    m_ruleSet.setRules(candidate.rules());
    announce(true);
    return true;
}

bool RuleStore::addRule(const Rule& rule)
{
    if (!m_ruleSet.addRule(rule)) {
        return false;
    }
    const bool persisted = save();
    announce(persisted);
    return persisted;
}

bool RuleStore::updateRule(const Rule& rule)
{
    if (!m_ruleSet.updateRule(rule)) {
        return false;
    }
    const bool persisted = save();
    announce(persisted);
    return persisted;
}

bool RuleStore::removeRule(const QUuid& id)
{
    if (!m_ruleSet.removeRule(id)) {
        return false;
    }
    const bool persisted = save();
    announce(persisted);
    return persisted;
}

bool RuleStore::setRuleEnabled(const QUuid& id, bool enabled)
{
    const auto existing = m_ruleSet.ruleById(id);
    if (!existing) {
        return false;
    }
    if (existing->enabled == enabled) {
        return saveUnchanged();
    }
    Rule updated = *existing;
    updated.enabled = enabled;
    if (!m_ruleSet.updateRule(updated)) {
        return false;
    }
    const bool persisted = save();
    announce(persisted);
    return persisted;
}

bool RuleStore::setRulePriority(const QUuid& id, int priority)
{
    const auto existing = m_ruleSet.ruleById(id);
    if (!existing) {
        return false;
    }
    if (existing->priority == priority) {
        return saveUnchanged();
    }
    Rule updated = *existing;
    updated.priority = priority;
    if (!m_ruleSet.updateRule(updated)) {
        return false;
    }
    const bool persisted = save();
    announce(persisted);
    return persisted;
}

} // namespace PhosphorRules
