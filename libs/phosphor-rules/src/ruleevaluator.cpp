// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/RuleEvaluator.h>

#include <PhosphorRules/FieldRegistry.h>

#include "rulelogging.h"

namespace PhosphorRules {

RuleEvaluator::RuleEvaluator(const RuleSet& ruleSet)
    : m_ruleSet(ruleSet)
    , m_actionRegistry(&ActionRegistry::instance())
    , m_fieldRegistry(&FieldRegistry::instance())
{
    // Compile eagerly on construction so concurrent read-only hasAnyMatch*()
    // calls use the flat compiled table without mutating evaluator state.
    ensureCompiled();
}

RuleEvaluator::RuleEvaluator(const RuleEvaluator& other)
    : m_ruleSet(other.m_ruleSet)
    , m_actionRegistry(other.m_actionRegistry)
    , m_fieldRegistry(other.m_fieldRegistry)
    , m_terminalScope(other.m_terminalScope)
    , m_scopeRevision(other.m_scopeRevision)
    , m_compiled(other.m_compiled)
    , m_compiledStamp(other.m_compiledStamp)
{
}

RuleEvaluator::CompilationStamp RuleEvaluator::currentStamp() const noexcept
{
    return CompilationStamp{
        .ruleSetRevision = m_ruleSet.revision(),
        .rulesSize = m_ruleSet.rules().size(),
        .actionRevision = m_actionRegistry->revision(),
        .fieldRevision = m_fieldRegistry->revision(),
        .scopeRevision = m_scopeRevision,
        .valid = true,
    };
}

bool RuleEvaluator::isExpressionCurrent() const noexcept
{
    return m_compiledStamp.valid && m_compiledStamp.ruleSetRevision == m_ruleSet.revision()
        && m_compiledStamp.rulesSize == m_ruleSet.rules().size()
        && m_compiledStamp.fieldRevision == m_fieldRegistry->revision();
}

const CompiledRuleTable& RuleEvaluator::ensureCompiled() const
{
    const CompilationStamp stamp = currentStamp();
    if (m_compiledStamp.valid && m_compiledStamp == stamp) {
        return m_compiled;
    }
    m_compiled.compile(m_ruleSet, m_terminalScope);
    m_compiledStamp = stamp;
    return m_compiled;
}

const CompiledRuleTable& RuleEvaluator::compiledTable() const
{
    return ensureCompiled();
}

ResolvedActions RuleEvaluator::resolve(const WindowQuery& query) const
{
    const QList<Rule>& rules = m_ruleSet.rules();
    qCDebug(lcRuleEval) << "resolve(): rules:" << rules.size() << "revision:" << m_ruleSet.revision()
                        << "screen:" << query.screenId << "appId:" << query.appId.value_or(QString());
    if (rules.isEmpty()) {
        return {};
    }

    const CompiledRuleTable& table = ensureCompiled();
    return table.resolve(query);
}

ResolvedActions RuleEvaluator::resolveFiltered(const WindowQuery& query,
                                               const std::function<bool(const Rule&)>& admit) const
{
    const QList<Rule>& rules = m_ruleSet.rules();
    qCDebug(lcRuleEval) << "resolve(): rules:" << rules.size() << "revision:" << m_ruleSet.revision()
                        << "screen:" << query.screenId << "appId:" << query.appId.value_or(QString());
    if (rules.isEmpty()) {
        return {};
    }

    const CompiledRuleTable& table = ensureCompiled();
    return table.resolveFiltered(query, m_ruleSet, admit);
}

bool RuleEvaluator::hasAnyMatch(const WindowQuery& query) const
{
    if (isExpressionCurrent()) {
        return m_compiled.hasAnyMatch(query);
    }
    for (const Rule& rule : m_ruleSet.rules()) {
        if (rule.enabled && rule.match.evaluate(query)) {
            return true;
        }
    }
    return false;
}

bool RuleEvaluator::hasAnyMatchFiltered(const WindowQuery& query, const std::function<bool(const Rule&)>& admit) const
{
    if (isExpressionCurrent()) {
        return m_compiled.hasAnyMatchFiltered(query, m_ruleSet, admit);
    }
    for (const Rule& rule : m_ruleSet.rules()) {
        if (rule.enabled && rule.match.evaluate(query) && (!admit || admit(rule))) {
            return true;
        }
    }
    return false;
}

bool RuleEvaluator::hasMatchTargetingFields(const WindowQuery& query, const QSet<Field>& fields) const
{
    if (isExpressionCurrent()) {
        return m_compiled.hasMatchTargetingFields(query, fields);
    }
    for (const Rule& rule : m_ruleSet.rules()) {
        if (rule.enabled && rule.match.referencesAnyField(fields) && rule.match.evaluate(query)) {
            return true;
        }
    }
    return false;
}

const Rule* RuleEvaluator::highestPriorityMatch(const WindowQuery& query,
                                                const std::function<bool(const Rule&)>& filter) const
{
    const QList<Rule>& rules = m_ruleSet.rules();
    if (rules.isEmpty()) {
        return nullptr;
    }
    const CompiledRuleTable& table = ensureCompiled();
    const std::optional<uint32_t> sourceIdx =
        filter ? table.highestPriorityMatchIndex(query, m_ruleSet, filter) : table.highestPriorityMatchIndex(query);
    if (!sourceIdx) {
        return nullptr;
    }
    return &rules.at(static_cast<qsizetype>(*sourceIdx));
}

template<typename ResolveFn>
ResolvedActions RuleEvaluator::resolveCachedImpl(const QString& windowId, ResolveFn&& compute) const
{
    const CompilationStamp stamp = currentStamp();
    if (m_cacheStamp.valid && m_cacheStamp == stamp) {
        if (const ResolvedActions* hit = m_cache.find(windowId)) {
            return *hit;
        }
    } else {
        m_cache.clear();
        m_cacheStamp = stamp;
    }

    ResolvedActions result = compute();
    m_cache.insert(windowId, result);
    return result;
}

ResolvedActions RuleEvaluator::resolveCached(const QString& windowId, const WindowQuery& query) const
{
    return resolveCachedImpl(windowId, [this, &query]() {
        return resolve(query);
    });
}

ResolvedActions RuleEvaluator::resolveCachedFiltered(const QString& windowId, const WindowQuery& query,
                                                     const std::function<bool(const Rule&)>& admit) const
{
    return resolveCachedImpl(windowId, [this, &query, &admit]() {
        return resolveFiltered(query, admit);
    });
}

std::optional<ResolvedActions> RuleEvaluator::resolveCachedIfPresent(const QString& windowId) const
{
    if (!m_cacheStamp.valid || m_cacheStamp != currentStamp()) {
        return std::nullopt;
    }
    if (const ResolvedActions* hit = m_cache.find(windowId)) {
        return *hit;
    }
    return std::nullopt;
}

void RuleEvaluator::clearCache() const
{
    m_cache.clear();
    m_cacheStamp.valid = false;
}

} // namespace PhosphorRules
