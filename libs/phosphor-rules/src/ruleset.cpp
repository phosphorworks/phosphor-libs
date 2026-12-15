// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/RuleSet.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSaveFile>

#include "rulelogging.h"

namespace PhosphorRules {

namespace {

constexpr QLatin1StringView kKeyVersion{"_version"};
constexpr QLatin1StringView kKeyRules{"rules"};

/// Upper bound on a rule-store file. A legitimate window-rule store is a few
/// KB; anything past a few MB is corrupt or hostile and must not be slurped
/// whole into memory.
constexpr qint64 kMaxFileBytes = 8 * 1024 * 1024;

} // namespace

std::optional<Rule> RuleSet::ruleById(const QUuid& id) const
{
    const auto it = m_idIndex.constFind(id);
    if (it == m_idIndex.constEnd()) {
        return std::nullopt;
    }
    return m_rules.at(*it);
}

bool RuleSet::addRule(const Rule& rule)
{
    if (!rule.isValid()) {
        qCWarning(lcRule) << "addRule: rejecting invalid rule. id:" << rule.id.toString();
        return false;
    }
    if (m_idIndex.contains(rule.id)) {
        qCWarning(lcRule) << "addRule: rejecting rule with a colliding id:" << rule.id.toString();
        return false;
    }
    const int newIndex = static_cast<int>(m_rules.size());
    m_rules.append(rule);
    m_idIndex.insert(rule.id, newIndex);
    ++m_revision;
    return true;
}

bool RuleSet::updateRule(const Rule& rule)
{
    if (!rule.isValid()) {
        qCWarning(lcRule) << "updateRule: rejecting invalid rule. id:" << rule.id.toString();
        return false;
    }
    const auto it = m_idIndex.constFind(rule.id);
    if (it != m_idIndex.constEnd()) {
        m_rules[*it] = rule;
        ++m_revision;
        return true;
    }
    qCWarning(lcRule) << "updateRule: no rule with id:" << rule.id.toString();
    return false;
}

bool RuleSet::removeRule(const QUuid& id)
{
    const auto it = m_idIndex.constFind(id);
    if (it == m_idIndex.constEnd()) {
        return false;
    }
    const int removedIndex = *it;
    m_idIndex.erase(it);
    m_rules.removeAt(removedIndex);
    for (int i = removedIndex; i < m_rules.size(); ++i) {
        m_idIndex[m_rules.at(i).id] = i;
    }
    ++m_revision;
    return true;
}

int RuleSet::setRules(const QList<Rule>& rules)
{
    QList<Rule> validated;
    validated.reserve(rules.size());
    QHash<QUuid, int> newIndex;
    newIndex.reserve(rules.size());
    for (const Rule& rule : rules) {
        if (!rule.isValid()) {
            qCWarning(lcRule) << "setRules: dropping invalid rule. id:" << rule.id.toString();
            continue;
        }
        if (newIndex.contains(rule.id)) {
            qCWarning(lcRule) << "setRules: dropping rule with a duplicate id:" << rule.id.toString();
            continue;
        }
        newIndex.insert(rule.id, static_cast<int>(validated.size()));
        validated.append(rule);
    }
    m_rules = std::move(validated);
    m_idIndex = std::move(newIndex);
    ++m_revision;
    qCInfo(lcRule) << "setRules: replaced rule list — count:" << m_rules.size() << "revision:" << m_revision;
    return m_rules.size();
}

void RuleSet::clear()
{
    // Clearing an already-empty set is not a mutation — do not bump the
    // revision (a bump would needlessly invalidate the evaluator's cache).
    if (m_rules.isEmpty()) {
        return;
    }
    m_rules.clear();
    m_idIndex.clear();
    ++m_revision;
}

QJsonObject RuleSet::toJson() const
{
    QJsonObject o;
    o.insert(kKeyVersion, SchemaVersion);
    QJsonArray arr;
    for (const Rule& rule : m_rules) {
        arr.append(rule.toJson());
    }
    o.insert(kKeyRules, arr);
    return o;
}

std::optional<RuleSet> RuleSet::fromJson(const QJsonObject& obj)
{
    // The library refuses any version other than its own — migration is the
    // config layer's job, never the library's.
    const QJsonValue versionValue = obj.value(kKeyVersion);
    if (!versionValue.isDouble() || versionValue.toInt() != SchemaVersion) {
        qCWarning(lcRule).nospace() << "RuleSet::fromJson refusing a non-v" << SchemaVersion
                                    << " document. _version: " << versionValue;
        return std::nullopt;
    }

    RuleSet set;
    const QJsonValue rulesValue = obj.value(kKeyRules);
    if (!rulesValue.isArray()) {
        qCWarning(lcRule) << "RuleSet::fromJson: `rules` is missing or not an array — loading empty set.";
        return set;
    }
    for (const QJsonValue& v : rulesValue.toArray()) {
        if (!v.isObject()) {
            qCWarning(lcRule) << "RuleSet::fromJson: rule entry is not an object — dropping.";
            continue;
        }
        const auto rule = Rule::fromJson(v.toObject());
        if (!rule) {
            continue;
        }
        if (set.m_idIndex.contains(rule->id)) {
            qCWarning(lcRule) << "RuleSet::fromJson: dropping rule with a duplicate id:" << rule->id.toString();
            continue;
        }
        // Semantic compatibility check — distinct from `Rule::fromJson`'s
        // structural validation. The rule is kept even on issue: a hand-edited
        // store can legitimately carry an action/match mismatch the user wants
        // to see (and fix from the settings UI) rather than have silently
        // dropped. Settings re-runs the same check to badge the offending rule.
        for (const ValidationIssue& issue : rule->validationIssues()) {
            qCWarning(lcRule).nospace() << "RuleSet::fromJson: rule has a validation issue — keeping the rule. id: "
                                        << rule->id.toString() << " action index: " << issue.actionIndex
                                        << " action type: " << issue.actionType << " message: " << issue.message;
        }
        set.m_idIndex.insert(rule->id, static_cast<int>(set.m_rules.size()));
        set.m_rules.append(*rule);
    }
    // A freshly loaded set starts at revision 0 — the load is the baseline.
    set.m_revision = 0;
    return set;
}

std::optional<RuleSet> RuleSet::loadFromFile(const QString& path)
{
    QFile file(path);
    if (!file.exists()) {
        qCWarning(lcRule) << "RuleSet::loadFromFile: file does not exist:" << path;
        return std::nullopt;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcRule) << "RuleSet::loadFromFile: cannot open file:" << path << file.errorString();
        return std::nullopt;
    }
    // Reject an implausibly large file before reading it — a corrupt or
    // hostile store must not be slurped whole into memory.
    if (file.size() > kMaxFileBytes) {
        qCWarning(lcRule) << "RuleSet::loadFromFile: file exceeds the" << kMaxFileBytes
                          << "byte cap — refusing to load:" << path << "size:" << file.size();
        return std::nullopt;
    }
    const QByteArray data = file.readAll();
    file.close();

    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lcRule) << "RuleSet::loadFromFile: malformed JSON in" << path << error.errorString();
        return std::nullopt;
    }
    return fromJson(doc.object());
}

bool RuleSet::saveToFile(const QString& path) const
{
    // QSaveFile gives atomic temp-write + rename — a crash mid-write never
    // leaves a truncated rule store.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        qCWarning(lcRule) << "RuleSet::saveToFile: cannot open file for writing:" << path << file.errorString();
        return false;
    }
    const QJsonDocument doc(toJson());
    const QByteArray payload = doc.toJson(QJsonDocument::Indented);
    // A short write (fewer bytes than the payload) is as much a failure as a
    // negative return — a disk-full condition truncates without erroring.
    if (file.write(payload) != payload.size()) {
        qCWarning(lcRule) << "RuleSet::saveToFile: write failed:" << path << file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        qCWarning(lcRule) << "RuleSet::saveToFile: commit failed:" << path << file.errorString();
        return false;
    }
    return true;
}

} // namespace PhosphorRules
