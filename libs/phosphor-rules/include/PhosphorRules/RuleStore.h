// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUuid>

#include <chrono>
#include <expected>
#include <functional>

#include "RuleSet.h"
#include "phosphorrules_export.h"

namespace PhosphorRules {

/// A mistake in one rule of the file of a @ref RuleStore.
struct RuleMistake
{
    /// As a text of @ref RuleSet::mistakes().
    QString reason;
    /// True when the version from before counts. Else the store left the entry
    /// out: PhosphorFsLoader::SettingsFallback::LeftOut.
    bool keepsRule = false;
    /// The entry as the file has it. The reason of a rule without a name has
    /// the number of the entry, which a save can change.
    QJsonValue source;

    bool operator==(const RuleMistake&) const = default;
};

/**
 * @brief Persistent store for the unified Rule set.
 *
 * Owns an in-memory @ref RuleSet and persists it to a caller-supplied
 * file path (for example @c ~/.config/phosphor-works/<app>/rules.json,
 * schema v4). The daemon is the primary writer — settings / KCM normally
 * mutate the store over D-Bus — but the file is also rewritten out of
 * process (settings reset, config import, hand edits), which an owner picks
 * up through @ref RuleStoreWatcher or an explicit @ref load().
 *
 * The store is the runtime counterpart of the config migration: @c migrateV3ToV4
 * writes the initial store as @c windowrules.json, then the v4→v5 conversion
 * renames it to @c rules.json. The store reads that file on daemon start and
 * owns every subsequent mutation.
 *
 * Loader robustness follows the @ref RuleSet contract: a missing file
 * yields an empty set (a fresh install or a config that never had any rules),
 * and an unreadable or mid-save truncated file preserves the prior in-memory set and
 * refuses destructive saves until a clean reload.
 *
 * A rule with a mistake (see @ref Rule::parse) keeps the version from before
 * when this store read or wrote one with the same id. Else the store leaves the
 * rule out. All other rules count. A save writes the wrong entry back as the
 * user wrote it, until the user corrects it, or this store changes or removes
 * that rule. When the file has a good entry with the same id too, the wrong one
 * stays also after a change. @ref mistakes() gives the reasons for a message.
 *
 * Every save serializes through an advisory file lock, re-reads the current
 * on-disk file, performs a 3-way merge by rule ID against the snapshot from
 * the last load or save (preserving rules added or edited by concurrent
 * writers as well as unknown top-level JSON fields), and writes atomically
 * via @c QSaveFile.
 *
 * This class lives in the LGPL @c phosphor-rules library so that both lower-
 * level registries and daemons can own or borrow it without a license
 * dependency inversion. It is a plain @c QObject (Qt6::Core only) — it never
 * derives a config location itself; the caller passes the path.
 *
 * Separate-process consumers that own their own store and have no D-Bus path to
 * the daemon (a standalone settings app or layout editor) can
 * opt into cross-process auto-reload via @ref RuleStoreWatcher, which
 * watches the file and drives @ref load() on external writes. The store's
 * idempotent @ref load() (it emits no change for unchanged content) makes that
 * watcher's self-write events harmless without any extra bookkeeping here.
 */
class PHOSPHORRULES_EXPORT RuleStore : public QObject
{
    Q_OBJECT

public:
    /**
     * @param filePath Absolute path to @c rules.json. Required — the
     *                 library never derives config locations; an empty path
     *                 is a developer error and is asserted against.
     * @param parent   Qt parent.
     */
    explicit RuleStore(const QString& filePath, QObject* parent = nullptr);
    ~RuleStore() override = default;

    /// The backing file path.
    QString filePath() const
    {
        return m_filePath;
    }

    /// Read-only access to the live rule set.
    const RuleSet& ruleSet() const
    {
        return m_ruleSet;
    }

    /// Number of rules in the store.
    int count() const
    {
        return m_ruleSet.count();
    }

    /// True if a rule with @p id is present.
    bool contains(const QUuid& id) const
    {
        return m_ruleSet.ruleById(id).has_value();
    }

    /// True when the most recent load or save encountered an unreadable file
    /// (open error, size cap, parse error, wrong version, no list of rules) or a blank one, also
    /// when the store held no rules yet. While true, @ref save() refuses to
    /// overwrite disk until a subsequent @ref load() reads a valid file (or
    /// observes a missing file).
    bool loadFailed() const
    {
        return m_loadFailed;
    }

    /// True when the most recent @ref load() or refused save observed an empty
    /// or whitespace-only file.
    bool blankFile() const
    {
        return m_blankFile;
    }

    /// The wrong rules that the last @ref load() or save found or left in the
    /// file. A file that cannot be read does not change them, and a missing one
    /// clears them. A host that follows the file itself calls @ref load()
    /// first. That call also drops a change in memory that no save wrote.
    QList<RuleMistake> mistakes() const
    {
        return m_mistakes;
    }

    /// The mistakes that `load()` finds in @p document, the content of the
    /// file, or the reason why it refuses the whole document. This changes
    /// nothing, so a host that applies several files together can tell the
    /// mistakes before it loads the rules. `load()` also refuses a file of more
    /// than 8 MiB, which this cannot see.
    [[nodiscard]] std::expected<QList<RuleMistake>, QString> mistakesIn(const QJsonObject& document) const;

    /// The document that the last save wrote. Empty before the first save and
    /// after each call. A host that follows the file compares it with the
    /// content of the file: a wrong rule that the user knows, and that a save
    /// of this store left in the file, needs no second message.
    [[nodiscard]] QJsonObject takeWrittenDocument();

    // ─── Persistence ──────────────────────────────────────────────────────

    /// (Re)load from disk. A missing file on an empty store is not an error,
    /// and the store starts empty. An unreadable file, or a missing or blank
    /// file after the store already held rules, preserves the prior in-memory
    /// set and does not emit @ref rulesChanged. Unreadable and blank files
    /// also set @ref loadFailed() so saves cannot overwrite them. Replaces the
    /// in-memory set and emits @ref rulesChanged only when a valid read
    /// differs from the in-memory set. An idempotent re-load of an unchanged
    /// file does not emit (downstream cache flushes would otherwise fire for
    /// nothing), unless the last emission was @c false: then @c true tells that
    /// the file has the rules.
    void load();

    /// Persist the in-memory set to disk under an advisory file lock. Re-reads
    /// the latest file, merges changes by rule ID (and by rule field when both
    /// sides modified the same rule) against the last loaded or saved snapshot
    /// while preserving unknown top-level JSON fields, and writes atomically
    /// via temp file + rename. Returns false on lock failure, unreadable or
    /// truncated disk state, or I/O failure. Does not emit @ref rulesChanged
    /// (the in-memory state did not change). After an emission of @c false, the
    /// next @ref load() or mutator call with unchanged rules emits the @c true.
    bool save();

    // ─── Mutation — every mutator persists then emits rulesChanged ────────
    //
    // Every mutator keeps the in-memory set and the on-disk file consistent:
    // the in-memory set is updated first, then persisted. A failed `save()`
    // makes the mutator return false — the in-memory set still reflects the
    // requested change, but the caller knows the file is now stale. Only
    // commitAllRules() keeps the old set then.

    /// Replace the entire rule list. Invalid rules are dropped. Returns false
    /// when the file was not written. A list that equals the current set
    /// writes nothing when the last save reached a file that can still be read.
    /// Else it tries to write again. It emits only the @c true that is still
    /// missing after an emission of @c false. True means that the change
    /// is in the file, merged with the changes of other writers as @ref save()
    /// does it. A rule that another writer removed or changed can thus differ
    /// until the next @ref load().
    bool setAllRules(const QList<Rule>& rules);

    /// As @ref setAllRules, but all or nothing: it writes the file first. When
    /// that fails, the rules in memory stay as they were, @ref rulesChanged is
    /// not emitted, and this returns false.
    bool commitAllRules(const QList<Rule>& rules);

    /// Append a rule. Returns false if the rule is invalid, its id collides
    /// with an existing rule (no persist, no emit), or the persist failed.
    bool addRule(const Rule& rule);

    /// Replace the rule with the same id. Returns false if no such rule
    /// exists, the replacement is invalid, or the persist failed.
    bool updateRule(const Rule& rule);

    /// Remove the rule with @p id. Returns false if no such rule exists or
    /// the persist failed.
    bool removeRule(const QUuid& id);

    /// Set the enabled flag of the rule with @p id. Returns false if no
    /// such rule exists or the persist failed. An unchanged value acts as an
    /// unchanged list in @ref setAllRules.
    bool setRuleEnabled(const QUuid& id, bool enabled);

    /// Set the priority of the rule with @p id. Returns false if no such
    /// rule exists or the persist failed. An unchanged value acts as an
    /// unchanged list in @ref setAllRules.
    bool setRulePriority(const QUuid& id, int priority);

    /// Let @p condition decide before each save whether this store may write.
    /// Each load asks it too.
    /// While it returns false, a save fails and the rules stay in memory only.
    /// A load() then keeps them, so call load() when the condition is true again.
    /// For a program whose rules come from a conversion that is still due: a
    /// file that this store makes would look like the result of it.
    void setSaveCondition(std::function<bool()> condition);
    /// Whether the condition of @ref setSaveCondition lets a save write. Files
    /// that belong to the rules follow it too.
    bool maySave() const;

    /// Try a save again after @p interval when it failed because another
    /// program held the lock of the file, until it works or fails for another
    /// reason. Until then a @ref load() tries it too, and keeps the rules of
    /// memory when the file is still in use. @ref rulesChanged tells with
    /// @c true that the file has them. Zero, the default, tries nothing by
    /// itself. For a program whose changes apply before their save. A try by
    /// itself does not wait for the lock.
    void setRetryInterval(std::chrono::milliseconds interval);
    /// Write the rules that wait for such a try now, for example before the
    /// program ends. Returns false when this try fails.
    bool savePending();
    /// Whether the last write failed because another program held the lock of
    /// the file until the time was over. After a mutator that returned false
    /// for a refused write, a program can thus tell the user to try again.
    bool lockTimedOut() const
    {
        return m_lockTimedOut;
    }

Q_SIGNALS:
    /// Emitted whenever the in-memory rule set changes (load or any mutator).
    /// It is also emitted with @c true when a load or a mutator finds that the
    /// file now has the rules of an earlier emission with @c false.
    ///
    /// @p persisted reports whether the change was written to disk
    /// successfully. @c true is the normal case (and is always true for a
    /// load — the disk is the source). @c false signals "in-memory state
    /// changed but the persist failed" — consumers that need to differentiate
    /// "user saved" from "user edited but the rule store is now divergent
    /// from disk" can branch on this flag.
    void rulesChanged(bool persisted);

private:
    /// Merge @p rules with the file and write it.
    bool writeRules(const QList<Rule>& rules);
    /// The result of a change that changes nothing in memory. It writes the
    /// rules that an earlier save did not.
    bool saveUnchanged();
    void announce(bool persisted);

    QString m_filePath;
    RuleSet m_ruleSet;
    std::function<bool()> m_saveCondition;
    /// Whether memory has rules that the condition kept out of the file.
    bool m_hasHeldRules = false;
    /// Tries a save again. See setRetryInterval().
    QTimer m_retryTimer{this};
    /// Whether the last writeRules() did not get the lock in time.
    bool m_lockTimedOut = false;
    QList<Rule> m_baseRules;
    QList<RuleMistake> m_mistakes;
    QJsonObject m_writtenDocument;
    bool m_loadFailed = false;
    bool m_blankFile = false;
    // The file has the rules in memory.
    bool m_persisted = true;
    // The value of the last rulesChanged.
    bool m_announcedPersisted = true;
};

} // namespace PhosphorRules
