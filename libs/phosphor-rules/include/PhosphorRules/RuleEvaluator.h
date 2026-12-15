// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QSet>
#include <QString>

#include <functional>
#include <optional>

#include "CompiledRuleTable.h"
#include "FieldRegistry.h"
#include "RuleAction.h"
#include "RuleSet.h"
#include "WindowQuery.h"
#include "phosphorrules_export.h"

namespace PhosphorRules {

/**
 * @brief Resolves a WindowQuery against a bound RuleSet.
 *
 * `resolve()` walks enabled rules in descending priority with list-order
 * tie-breaking. Each slot keeps the first action that fills it. A matching
 * in-scope terminal action stops the walk and marks the result excluded.
 *
 * The evaluator compiles enabled rules into a flat @ref CompiledRuleTable once
 * per rule-set, registry, and scope revision. `resolveCached()` caches verdicts
 * in a bounded @ref RuleMatchCache keyed on `(windowId, revision)`. A revision
 * change invalidates stale entries on the next cache access. Call
 * `clearCache()` or `evictCached()` after metadata changes outside the rule
 * set.
 *
 * The caller owns the bound @ref RuleSet and must keep it alive longer than the
 * evaluator.
 *
 * Thread-safety: `hasAnyMatch()`, `hasAnyMatchFiltered()`, and
 * `hasMatchTargetingFields()` do not mutate evaluator state. Concurrent calls
 * among those three methods are safe when the rule set and registries do not
 * mutate and no rule uses a `Regex` leaf. All other methods mutate internal
 * caches or compiled state and require external serialization.
 */
class PHOSPHORRULES_EXPORT RuleEvaluator
{
public:
    explicit RuleEvaluator(const RuleSet& ruleSet);
    RuleEvaluator(const RuleEvaluator& other);
    ~RuleEvaluator() = default;

    RuleEvaluator& operator=(const RuleEvaluator&) = delete;

    /// Resolve @p query against the bound rule set. Always recomputes.
    ResolvedActions resolve(const WindowQuery& query) const;

    /// Resolve @p query while considering only rules that @p admit accepts.
    /// An absent field fails positive leaves but matches `None{}` negations.
    /// Callers that omit a field filter out rules that negate it structurally.
    /// An empty @p admit behaves like resolve().
    ResolvedActions resolveFiltered(const WindowQuery& query, const std::function<bool(const Rule&)>& admit) const;

    /// Resolve with a `(windowId, revision)` cache. @p windowId is the
    /// caller's stable per-window key (the `appId|instanceId` composite id).
    /// A cache entry from a stale revision is discarded on access.
    ResolvedActions resolveCached(const QString& windowId, const WindowQuery& query) const;

    /// Cached resolve combining @ref resolveCached with @ref resolveFiltered.
    /// The cache keys on `(windowId, revision)` alone and ignores @p admit on a
    /// hit. Every caller sharing an evaluator must pass an equivalent @p admit.
    ResolvedActions resolveCachedFiltered(const QString& windowId, const WindowQuery& query,
                                          const std::function<bool(const Rule&)>& admit) const;

    /// Peek the match cache without resolving. Returns the cached verdict for
    /// @p windowId when present at the current revision, or nullopt otherwise.
    std::optional<ResolvedActions> resolveCachedIfPresent(const QString& windowId) const;

    /// True if at least one enabled rule matches @p query without allocating
    /// a ResolvedActions.
    bool hasAnyMatch(const WindowQuery& query) const;

    /// True if at least one enabled rule both matches @p query and references
    /// one of @p fields in its match expression.
    bool hasMatchTargetingFields(const WindowQuery& query, const QSet<Field>& fields) const;

    /// True if at least one enabled rule matches @p query and passes @p admit.
    bool hasAnyMatchFiltered(const WindowQuery& query, const std::function<bool(const Rule&)>& admit) const;

    /// The single highest-priority enabled rule that matches @p query and
    /// passes the optional @p filter, or nullptr if none qualifies.
    const Rule* highestPriorityMatch(const WindowQuery& query,
                                     const std::function<bool(const Rule&)>& filter = {}) const;

    /// Drop the entire match cache.
    void clearCache() const;

    /// Drop one window's cache entry in O(1). No-op when absent.
    void evictCached(const QString& windowId) const
    {
        m_cache.evict(windowId);
    }

    /// Restrict which terminal action types this evaluator honors.
    void setTerminalActionScope(QSet<QString> honoredTypes)
    {
        m_terminalScope = std::move(honoredTypes);
        ++m_scopeRevision;
        clearCache();
    }

    /// Honor the terminal types of the registered @p scope (see EvaluatorScope).
    void useEvaluatorScope(const EvaluatorScope& scope)
    {
        setTerminalActionScope(QSet<QString>(scope.terminalTypes.cbegin(), scope.terminalTypes.cend()));
    }

    /// Number of live cache entries.
    int cacheSize() const noexcept
    {
        return m_cache.size();
    }

    const RuleSet& ruleSet() const noexcept
    {
        return m_ruleSet;
    }

    /// Read-only access to the compiled bytecode table. Recompiles when stale.
    const CompiledRuleTable& compiledTable() const;

    /// Read-only access to the backing data-oriented match cache.
    const RuleMatchCache& matchCache() const noexcept
    {
        return m_cache;
    }

    /// Upper bound on live `resolveCached` entries.
    static constexpr int kMaxCacheEntries = static_cast<int>(RuleMatchCache::kDefaultMaxEntries);

private:
    struct CompilationStamp
    {
        quint64 ruleSetRevision = 0;
        qsizetype rulesSize = 0;
        quint64 actionRevision = 0;
        quint64 fieldRevision = 0;
        quint64 scopeRevision = 0;
        bool valid = false;

        bool operator==(const CompilationStamp&) const noexcept = default;
    };

    [[nodiscard]] CompilationStamp currentStamp() const noexcept;
    [[nodiscard]] bool isExpressionCurrent() const noexcept;
    const CompiledRuleTable& ensureCompiled() const;

    template<typename ResolveFn>
    ResolvedActions resolveCachedImpl(const QString& windowId, ResolveFn&& compute) const;

    const RuleSet& m_ruleSet;
    const ActionRegistry* m_actionRegistry = nullptr;
    const FieldRegistry* m_fieldRegistry = nullptr;
    std::optional<QSet<QString>> m_terminalScope;
    quint64 m_scopeRevision = 0;

    mutable RuleMatchCache m_cache{static_cast<uint32_t>(kMaxCacheEntries)};
    mutable CompilationStamp m_cacheStamp;

    mutable CompiledRuleTable m_compiled;
    mutable CompilationStamp m_compiledStamp;
};

} // namespace PhosphorRules
