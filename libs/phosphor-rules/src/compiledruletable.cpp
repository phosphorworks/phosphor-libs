// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/CompiledRuleTable.h>

#include <PhosphorRules/FieldRegistry.h>
#include <PhosphorRules/MatchExpression.h>

#include <QHash>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <utility>

#include "windowquery_internal.h"

namespace PhosphorRules {

namespace {

static_assert(BuiltinFieldCount <= 64, "CompiledRuleTable::builtinFieldMask requires BuiltinFieldCount <= 64");

constexpr uint32_t kInvalidSlotId = std::numeric_limits<uint32_t>::max();
constexpr size_t kMaxBucketCount = size_t{1} << (std::numeric_limits<size_t>::digits - 1);

[[nodiscard]] size_t nextPowerOfTwo(size_t value) noexcept
{
    if (value <= 16U) {
        return 16U;
    }
    if (value >= kMaxBucketCount) {
        return kMaxBucketCount;
    }
    return std::bit_ceil(value);
}

[[nodiscard]] uint32_t nextGeneration(uint32_t gen) noexcept
{
    ++gen;
    return gen == 0 ? 1U : gen;
}

} // namespace

// ── ResolvedActions ─────────────────────────────────────────────────────

bool ResolvedActions::hasSlot(const QString& slot) const
{
    const size_t h = qHash(slot, 0);
    for (const SlotEntry& entry : m_slots) {
        if (entry.slotHash == h && entry.slot == slot) {
            return true;
        }
    }
    return false;
}

std::optional<RuleAction> ResolvedActions::slot(const QString& slot) const
{
    const size_t h = qHash(slot, 0);
    for (const SlotEntry& entry : m_slots) {
        if (entry.slotHash == h && entry.slot == slot) {
            return entry.action;
        }
    }
    return std::nullopt;
}

QStringList ResolvedActions::filledSlots() const
{
    QStringList keys;
    keys.reserve(m_slots.size());
    for (const SlotEntry& entry : m_slots) {
        keys.append(entry.slot);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

bool ResolvedActions::fillSlot(const QString& slot, const RuleAction& action)
{
    // First-action-per-slot wins. A slot is filled the moment any action lands
    // in it, even an action with empty params.
    const size_t h = qHash(slot, 0);
    for (const SlotEntry& entry : m_slots) {
        if (entry.slotHash == h && entry.slot == slot) {
            return false;
        }
    }
    m_slots.append(SlotEntry{slot, h, action});
    return true;
}

bool ResolvedActions::operator==(const ResolvedActions& other) const
{
    if (m_excluded != other.m_excluded || m_slots.size() != other.m_slots.size()) {
        return false;
    }
    for (const SlotEntry& entry : m_slots) {
        bool found = false;
        for (const SlotEntry& rhs : other.m_slots) {
            if (rhs.slotHash == entry.slotHash && rhs.slot == entry.slot) {
                if (rhs.action != entry.action) {
                    return false;
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

void ResolvedActions::reserveSlots(qsizetype count)
{
    m_slots.reserve(count);
}

void ResolvedActions::appendUniqueSlot(const QString& slot, size_t hash, const RuleAction& action)
{
    m_slots.append(SlotEntry{slot, hash, action});
}

// ── RuleMatchCache ──────────────────────────────────────────────────────

RuleMatchCache::RuleMatchCache(uint32_t maxEntries)
    : m_maxEntries(maxEntries)
{
}

RuleMatchCache::RuleMatchCache(RuleMatchCache&& other) noexcept
    : m_hashes(std::move(other.m_hashes))
    , m_keys(std::move(other.m_keys))
    , m_denseToSlot(std::move(other.m_denseToSlot))
    , m_slots(std::move(other.m_slots))
    , m_freeSlots(std::move(other.m_freeSlots))
    , m_fifoPrev(std::move(other.m_fifoPrev))
    , m_fifoNext(std::move(other.m_fifoNext))
    , m_buckets(std::move(other.m_buckets))
    , m_coldActions(std::move(other.m_coldActions))
    , m_hashSeed(other.m_hashSeed)
    , m_fifoHead(std::exchange(other.m_fifoHead, kInvalidIndex))
    , m_fifoTail(std::exchange(other.m_fifoTail, kInvalidIndex))
    , m_maxEntries(other.m_maxEntries)
{
}

RuleMatchCache& RuleMatchCache::operator=(RuleMatchCache&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    m_hashes = std::move(other.m_hashes);
    m_keys = std::move(other.m_keys);
    m_denseToSlot = std::move(other.m_denseToSlot);
    m_slots = std::move(other.m_slots);
    m_freeSlots = std::move(other.m_freeSlots);
    m_fifoPrev = std::move(other.m_fifoPrev);
    m_fifoNext = std::move(other.m_fifoNext);
    m_buckets = std::move(other.m_buckets);
    m_coldActions = std::move(other.m_coldActions);
    m_hashSeed = other.m_hashSeed;
    m_fifoHead = std::exchange(other.m_fifoHead, kInvalidIndex);
    m_fifoTail = std::exchange(other.m_fifoTail, kInvalidIndex);
    m_maxEntries = other.m_maxEntries;
    return *this;
}

void RuleMatchCache::reserve(uint32_t count)
{
    if (count == 0 || m_maxEntries == 0) {
        return;
    }
    const size_t cap = std::min<size_t>(count, m_maxEntries);
    m_hashes.reserve(cap);
    m_keys.reserve(cap);
    m_denseToSlot.reserve(cap);
    m_coldActions.reserve(cap);
    m_slots.reserve(cap);
    m_freeSlots.reserve(cap);
    m_fifoPrev.reserve(cap);
    m_fifoNext.reserve(cap);

    const size_t doubled = (cap > kMaxBucketCount / 2U) ? kMaxBucketCount : (cap * 2U);
    const size_t neededBuckets = nextPowerOfTwo(doubled);
    if (neededBuckets > m_buckets.size()) {
        growBuckets(neededBuckets);
    }
}

void RuleMatchCache::growBuckets(size_t newBucketCount)
{
    std::vector<Bucket> grown(newBucketCount);
    const size_t mask = newBucketCount - 1U;
    const uint32_t count = static_cast<uint32_t>(m_hashes.size());
    for (uint32_t dense = 0; dense < count; ++dense) {
        const size_t h = m_hashes[dense];
        size_t idx = h & mask;
        while (grown[idx].slotIndex != kInvalidIndex) {
            idx = (idx + 1U) & mask;
        }
        grown[idx] = Bucket{h, m_denseToSlot[dense]};
    }
    m_buckets = std::move(grown);
}

void RuleMatchCache::ensureInsertCapacity()
{
    const size_t nextDenseSize = m_denseToSlot.size() + 1U;
    if (nextDenseSize > m_hashes.capacity() || nextDenseSize > m_keys.capacity()
        || nextDenseSize > m_denseToSlot.capacity() || nextDenseSize > m_coldActions.capacity()) {
        const size_t newCap = std::max<size_t>(16U, std::max(m_hashes.capacity() * 2U, nextDenseSize));
        m_hashes.reserve(newCap);
        m_keys.reserve(newCap);
        m_denseToSlot.reserve(newCap);
        m_coldActions.reserve(newCap);
    }
    if (m_freeSlots.empty()) {
        const size_t nextSlotSize = m_slots.size() + 1U;
        if (nextSlotSize > m_slots.capacity() || nextSlotSize > m_freeSlots.capacity()
            || nextSlotSize > m_fifoPrev.capacity() || nextSlotSize > m_fifoNext.capacity()) {
            const size_t newCap = std::max<size_t>(16U, std::max(m_slots.capacity() * 2U, nextSlotSize));
            m_slots.reserve(newCap);
            m_freeSlots.reserve(newCap);
            m_fifoPrev.reserve(newCap);
            m_fifoNext.reserve(newCap);
        }
    }
    if (m_buckets.empty() || nextDenseSize > m_buckets.size() / 2U) {
        const size_t newBucketCount = m_buckets.empty()
            ? 16U
            : ((m_buckets.size() >= kMaxBucketCount) ? kMaxBucketCount : (m_buckets.size() * 2U));
        growBuckets(newBucketCount);
    }
}

size_t RuleMatchCache::findBucket(const QString& key, size_t hash) const noexcept
{
    if (m_buckets.empty() || m_denseToSlot.empty()) {
        return std::numeric_limits<size_t>::max();
    }
    const size_t mask = m_buckets.size() - 1U;
    size_t idx = hash & mask;
    while (m_buckets[idx].slotIndex != kInvalidIndex) {
        if (m_buckets[idx].hash == hash) {
            const uint32_t dense = m_slots[m_buckets[idx].slotIndex].denseIndex;
            if (m_keys[dense] == key) {
                return idx;
            }
        }
        idx = (idx + 1U) & mask;
    }
    return std::numeric_limits<size_t>::max();
}

void RuleMatchCache::insertBucket(size_t hash, uint32_t slotIndex) noexcept
{
    const size_t mask = m_buckets.size() - 1U;
    size_t idx = hash & mask;
    while (m_buckets[idx].slotIndex != kInvalidIndex) {
        idx = (idx + 1U) & mask;
    }
    m_buckets[idx] = Bucket{hash, slotIndex};
}

void RuleMatchCache::eraseBucketAt(size_t pos) noexcept
{
    const size_t mask = m_buckets.size() - 1U;
    size_t hole = pos;
    size_t cur = (hole + 1U) & mask;
    while (m_buckets[cur].slotIndex != kInvalidIndex) {
        const size_t home = m_buckets[cur].hash & mask;
        if (((hole - home) & mask) < ((cur - home) & mask)) {
            m_buckets[hole] = m_buckets[cur];
            hole = cur;
        }
        cur = (cur + 1U) & mask;
    }
    m_buckets[hole] = Bucket{};
}

void RuleMatchCache::linkTail(uint32_t slotIndex) noexcept
{
    m_fifoPrev[slotIndex] = m_fifoTail;
    m_fifoNext[slotIndex] = kInvalidIndex;
    if (m_fifoTail != kInvalidIndex) {
        m_fifoNext[m_fifoTail] = slotIndex;
    } else {
        m_fifoHead = slotIndex;
    }
    m_fifoTail = slotIndex;
}

void RuleMatchCache::unlinkFifo(uint32_t slotIndex) noexcept
{
    const uint32_t prev = m_fifoPrev[slotIndex];
    const uint32_t next = m_fifoNext[slotIndex];
    if (prev != kInvalidIndex) {
        m_fifoNext[prev] = next;
    } else {
        m_fifoHead = next;
    }
    if (next != kInvalidIndex) {
        m_fifoPrev[next] = prev;
    } else {
        m_fifoTail = prev;
    }
    m_fifoPrev[slotIndex] = kInvalidIndex;
    m_fifoNext[slotIndex] = kInvalidIndex;
}

void RuleMatchCache::moveToTail(uint32_t slotIndex) noexcept
{
    if (slotIndex == m_fifoTail) {
        return;
    }
    unlinkFifo(slotIndex);
    linkTail(slotIndex);
}

void RuleMatchCache::removeSlot(uint32_t slotIndex) noexcept
{
    const uint32_t dense = m_slots[slotIndex].denseIndex;
    Q_ASSERT(dense != kInvalidIndex);
    if (dense == kInvalidIndex) {
        return;
    }

    const size_t h = m_hashes[dense];
    const size_t mask = m_buckets.size() - 1U;
    size_t idx = h & mask;
    while (m_buckets[idx].slotIndex != kInvalidIndex) {
        if (m_buckets[idx].slotIndex == slotIndex) {
            eraseBucketAt(idx);
            break;
        }
        idx = (idx + 1U) & mask;
    }

    unlinkFifo(slotIndex);

    const uint32_t last = static_cast<uint32_t>(m_denseToSlot.size() - 1U);
    if (dense != last) {
        const uint32_t movedSlot = m_denseToSlot[last];
        m_hashes[dense] = m_hashes[last];
        m_keys[dense] = std::move(m_keys[last]);
        m_coldActions[dense] = std::move(m_coldActions[last]);
        m_denseToSlot[dense] = movedSlot;
        m_slots[movedSlot].denseIndex = dense;
    }
    m_hashes.pop_back();
    m_keys.pop_back();
    m_coldActions.pop_back();
    m_denseToSlot.pop_back();

    m_slots[slotIndex].denseIndex = kInvalidIndex;
    m_slots[slotIndex].generation = nextGeneration(m_slots[slotIndex].generation);
    m_freeSlots.push_back(slotIndex);
}

void RuleMatchCache::evictOldest() noexcept
{
    if (m_fifoHead != kInvalidIndex) {
        removeSlot(m_fifoHead);
    }
}

RuleCacheHandle RuleMatchCache::insert(const QString& key, const ResolvedActions& actions)
{
    if (m_maxEntries == 0) {
        return {};
    }
    const size_t h = qHash(key, m_hashSeed);
    const size_t existingBucket = findBucket(key, h);
    if (existingBucket != std::numeric_limits<size_t>::max()) {
        const uint32_t slotIndex = m_buckets[existingBucket].slotIndex;
        const uint32_t dense = m_slots[slotIndex].denseIndex;
        m_coldActions[dense] = actions;
        moveToTail(slotIndex);
        return RuleCacheHandle{slotIndex, m_slots[slotIndex].generation};
    }

    if (m_denseToSlot.size() >= m_maxEntries) {
        evictOldest();
    }

    ensureInsertCapacity();

    uint32_t slotIndex = kInvalidIndex;
    if (!m_freeSlots.empty()) {
        slotIndex = m_freeSlots.back();
        m_freeSlots.pop_back();
    } else {
        slotIndex = static_cast<uint32_t>(m_slots.size());
        m_slots.push_back(Slot{});
        m_fifoPrev.push_back(kInvalidIndex);
        m_fifoNext.push_back(kInvalidIndex);
    }

    const uint32_t dense = static_cast<uint32_t>(m_denseToSlot.size());
    m_hashes.push_back(h);
    m_keys.push_back(key);
    m_denseToSlot.push_back(slotIndex);
    m_coldActions.push_back(actions);
    m_slots[slotIndex].denseIndex = dense;

    linkTail(slotIndex);
    insertBucket(h, slotIndex);
    return RuleCacheHandle{slotIndex, m_slots[slotIndex].generation};
}

RuleCacheHandle RuleMatchCache::lookupHandle(const QString& key) const noexcept
{
    const size_t h = qHash(key, m_hashSeed);
    const size_t bucketIdx = findBucket(key, h);
    if (bucketIdx == std::numeric_limits<size_t>::max()) {
        return {};
    }
    const uint32_t slotIndex = m_buckets[bucketIdx].slotIndex;
    return RuleCacheHandle{slotIndex, m_slots[slotIndex].generation};
}

const ResolvedActions* RuleMatchCache::get(RuleCacheHandle handle) const noexcept
{
    if (!isValid(handle)) {
        return nullptr;
    }
    return &m_coldActions[m_slots[handle.index].denseIndex];
}

bool RuleMatchCache::isValid(RuleCacheHandle handle) const noexcept
{
    return handle.isValid() && handle.index < m_slots.size() && m_slots[handle.index].denseIndex != kInvalidIndex
        && m_slots[handle.index].generation == handle.generation;
}

bool RuleMatchCache::evict(const QString& key) noexcept
{
    const size_t h = qHash(key, m_hashSeed);
    const size_t bucketIdx = findBucket(key, h);
    if (bucketIdx == std::numeric_limits<size_t>::max()) {
        return false;
    }
    removeSlot(m_buckets[bucketIdx].slotIndex);
    return true;
}

bool RuleMatchCache::evict(RuleCacheHandle handle) noexcept
{
    if (!isValid(handle)) {
        return false;
    }
    removeSlot(handle.index);
    return true;
}

void RuleMatchCache::clear() noexcept
{
    m_fifoHead = kInvalidIndex;
    m_fifoTail = kInvalidIndex;
    if (m_denseToSlot.empty()) {
        return;
    }
    for (uint32_t slotIndex : m_denseToSlot) {
        m_slots[slotIndex].denseIndex = kInvalidIndex;
        m_slots[slotIndex].generation = nextGeneration(m_slots[slotIndex].generation);
        m_fifoPrev[slotIndex] = kInvalidIndex;
        m_fifoNext[slotIndex] = kInvalidIndex;
        m_freeSlots.push_back(slotIndex);
    }
    m_hashes.clear();
    m_keys.clear();
    m_denseToSlot.clear();
    m_coldActions.clear();
    std::fill(m_buckets.begin(), m_buckets.end(), Bucket{});
}

// ── CompiledRuleTable ───────────────────────────────────────────────────

void CompiledRuleTable::clear() noexcept
{
    m_entryPc.clear();
    m_actionStart.clear();
    m_actionCount.clear();
    m_sourceRuleIndex.clear();
    m_builtinFieldMask.clear();
    m_regFieldStart.clear();
    m_regFieldCount.clear();
    m_ruleFlags.clear();
    m_instructions.clear();
    m_ruleRegisteredFields.clear();
    m_actionIsTerminal.clear();
    m_actionSlotId.clear();
    m_stringPool.clear();
    m_stringIsAscii.clear();
    m_regexPool.clear();
    m_registeredFields.clear();
    m_registeredDefaults.clear();
    m_registeredHasDefault.clear();
    m_slotNames.clear();
    m_slotHashes.clear();
    m_actionPayloads.clear();
}

int16_t CompiledRuleTable::internRegisteredField(Field field)
{
    const size_t count = m_registeredFields.size();
    for (size_t i = 0; i < count; ++i) {
        if (m_registeredFields[i] == field) {
            return static_cast<int16_t>(i);
        }
    }
    if (count >= static_cast<size_t>(std::numeric_limits<int16_t>::max())) {
        return -1;
    }
    const FieldDefinition* def = FieldRegistry::instance().find(field);
    m_registeredFields.push_back(field);
    if (def && def->defaultValue.isValid()) {
        m_registeredDefaults.push_back(def->defaultValue);
        m_registeredHasDefault.push_back(1);
    } else {
        m_registeredDefaults.push_back(QVariant{});
        m_registeredHasDefault.push_back(0);
    }
    return static_cast<int16_t>(count);
}

void CompiledRuleTable::collectReferencedFields(const MatchExpression& expr, uint64_t& builtinMask,
                                                std::vector<Field>& registeredOut) const
{
    if (expr.kind() == MatchExpression::Kind::Leaf) {
        if (expr.isOpaque()) {
            return;
        }
        const Field f = expr.predicate().field;
        if (isBuiltinField(f)) {
            builtinMask |= (1ULL << static_cast<unsigned>(static_cast<int>(f)));
        } else {
            if (std::find(registeredOut.begin(), registeredOut.end(), f) == registeredOut.end()) {
                registeredOut.push_back(f);
            }
        }
        return;
    }
    for (const MatchExpression& child : expr.children()) {
        collectReferencedFields(child, builtinMask, registeredOut);
    }
}

uint32_t CompiledRuleTable::compileLeaf(const MatchExpression& expr, uint32_t trueTarget, uint32_t falseTarget,
                                        std::vector<Instruction>& localInsns)
{
    if (expr.isOpaque()) {
        return falseTarget;
    }
    const MatchExpression::Predicate& pred = expr.predicate();
    const Field field = pred.field;
    const Operator op = pred.op;
    const bool builtin = isBuiltinField(field);
    const std::optional<FieldType> type = fieldType(field);
    if (!type) {
        return falseTarget;
    }

    Instruction insn;
    insn.onTrue = trueTarget;
    insn.onFalse = falseTarget;
    insn.op = static_cast<uint8_t>(op);

    int16_t encodedField = 0;
    if (builtin) {
        encodedField = static_cast<int16_t>(field);
    } else {
        encodedField = internRegisteredField(field);
        if (encodedField < 0) {
            return falseTarget;
        }
    }
    insn.field = encodedField;

    switch (*type) {
    case FieldType::Bool:
        if (op != Operator::Equals) {
            return falseTarget;
        }
        insn.kind = static_cast<uint8_t>(builtin ? LeafKind::BuiltinBool : LeafKind::RegisteredBool);
        insn.payload = pred.value.toBool() ? 1 : 0;
        break;
    case FieldType::Int:
        if (op != Operator::Equals && op != Operator::GreaterThan && op != Operator::LessThan) {
            return falseTarget;
        }
        insn.kind = static_cast<uint8_t>(builtin ? LeafKind::BuiltinInt : LeafKind::RegisteredInt);
        insn.payload = pred.value.toInt();
        break;
    case FieldType::Enum:
        if (op != Operator::Equals) {
            return falseTarget;
        }
        insn.kind = static_cast<uint8_t>(builtin ? LeafKind::BuiltinEnum : LeafKind::RegisteredEnum);
        insn.payload = pred.value.toInt();
        break;
    case FieldType::String:
        if (op == Operator::Regex) {
            if (!expr.m_compiledRegex || !expr.m_compiledRegex->isValid()) {
                return falseTarget;
            }
            const int32_t regexIdx = static_cast<int32_t>(m_regexPool.size());
            m_regexPool.push_back(expr.m_compiledRegex);
            insn.kind = static_cast<uint8_t>(builtin ? LeafKind::BuiltinRegex : LeafKind::RegisteredRegex);
            insn.payload = regexIdx;
        } else if (op == Operator::Equals || op == Operator::Contains || op == Operator::StartsWith
                   || op == Operator::EndsWith || op == Operator::AppIdMatches) {
            const QString pattern = pred.value.toString();
            if (op != Operator::Equals && pattern.isEmpty()) {
                return falseTarget;
            }
            const int32_t strIdx = static_cast<int32_t>(m_stringPool.size());
            if (op != Operator::AppIdMatches && Detail::isPureAscii(pattern)) {
                m_stringPool.push_back(pattern.toLower());
                m_stringIsAscii.push_back(1);
            } else {
                m_stringPool.push_back(pattern);
                m_stringIsAscii.push_back(0);
            }
            insn.kind = static_cast<uint8_t>(builtin ? LeafKind::BuiltinString : LeafKind::RegisteredString);
            insn.payload = strIdx;
        } else {
            return falseTarget;
        }
        break;
    }

    const uint32_t localIdx = static_cast<uint32_t>(localInsns.size());
    localInsns.push_back(insn);
    return localIdx;
}

uint32_t CompiledRuleTable::compileNode(const MatchExpression& expr, uint32_t trueTarget, uint32_t falseTarget,
                                        std::vector<Instruction>& localInsns)
{
    switch (expr.kind()) {
    case MatchExpression::Kind::Leaf:
        return compileLeaf(expr, trueTarget, falseTarget, localInsns);
    case MatchExpression::Kind::All: {
        const QList<MatchExpression>& children = expr.children();
        if (children.isEmpty()) {
            return trueTarget;
        }
        uint32_t next = trueTarget;
        for (qsizetype i = children.size() - 1; i >= 0; --i) {
            next = compileNode(children.at(i), next, falseTarget, localInsns);
        }
        return next;
    }
    case MatchExpression::Kind::Any: {
        const QList<MatchExpression>& children = expr.children();
        if (children.isEmpty()) {
            return falseTarget;
        }
        uint32_t next = falseTarget;
        for (qsizetype i = children.size() - 1; i >= 0; --i) {
            next = compileNode(children.at(i), trueTarget, next, localInsns);
        }
        return next;
    }
    case MatchExpression::Kind::None: {
        const QList<MatchExpression>& children = expr.children();
        if (children.isEmpty()) {
            return trueTarget;
        }
        uint32_t next = trueTarget;
        for (qsizetype i = children.size() - 1; i >= 0; --i) {
            next = compileNode(children.at(i), falseTarget, next, localInsns);
        }
        return next;
    }
    }
    return falseTarget;
}

uint32_t CompiledRuleTable::compileExpression(const MatchExpression& expr, std::vector<Instruction>& localInsns)
{
    if (expr.hasOpaqueLeaf()) {
        return kResultFalse;
    }
    localInsns.clear();
    const uint32_t entry = compileNode(expr, kResultTrue, kResultFalse, localInsns);
    if (entry >= kResultBase || localInsns.empty()) {
        return entry;
    }
    const uint32_t count = static_cast<uint32_t>(localInsns.size());
    const uint32_t base = static_cast<uint32_t>(m_instructions.size());
    std::reverse(localInsns.begin(), localInsns.end());
    const auto remap = [count, base](uint32_t target) -> uint32_t {
        return (target >= kResultBase) ? target : (base + (count - 1U - target));
    };
    for (Instruction& insn : localInsns) {
        insn.onTrue = remap(insn.onTrue);
        insn.onFalse = remap(insn.onFalse);
        m_instructions.push_back(insn);
    }
    return remap(entry);
}

void CompiledRuleTable::compile(const RuleSet& ruleSet, const std::optional<QSet<QString>>& terminalScope)
{
    clear();

    const QList<Rule>& rules = ruleSet.rules();
    if (rules.isEmpty()) {
        return;
    }

    // Collect enabled rule indices and sort by descending priority, stable list-order tie-break.
    std::vector<uint32_t> enabledOrder;
    enabledOrder.reserve(static_cast<size_t>(rules.size()));
    for (qsizetype i = 0; i < rules.size(); ++i) {
        if (rules.at(i).enabled) {
            enabledOrder.push_back(static_cast<uint32_t>(i));
        }
    }
    if (enabledOrder.empty()) {
        return;
    }

    std::stable_sort(enabledOrder.begin(), enabledOrder.end(), [&rules](uint32_t a, uint32_t b) {
        return rules.at(static_cast<qsizetype>(a)).priority > rules.at(static_cast<qsizetype>(b)).priority;
    });

    const size_t ruleCount = enabledOrder.size();
    m_entryPc.reserve(ruleCount);
    m_actionStart.reserve(ruleCount);
    m_actionCount.reserve(ruleCount);
    m_sourceRuleIndex.reserve(ruleCount);
    m_builtinFieldMask.reserve(ruleCount);
    m_regFieldStart.reserve(ruleCount);
    m_regFieldCount.reserve(ruleCount);
    m_ruleFlags.reserve(ruleCount);

    const ActionRegistry& registry = ActionRegistry::instance();
    std::vector<Instruction> localInsns;
    localInsns.reserve(16);
    std::vector<Field> ruleRegFields;
    ruleRegFields.reserve(8);

    QHash<QString, uint32_t> slotLookup;
    const auto internSlotFast = [this, &slotLookup](const QString& slot) -> uint32_t {
        const auto it = slotLookup.constFind(slot);
        if (it != slotLookup.constEnd()) {
            return *it;
        }
        const uint32_t id = static_cast<uint32_t>(m_slotNames.size());
        m_slotNames.push_back(slot);
        m_slotHashes.push_back(qHash(slot, 0));
        slotLookup.insert(slot, id);
        return id;
    };

    for (uint32_t sourceIdx : enabledOrder) {
        const Rule& rule = rules.at(static_cast<qsizetype>(sourceIdx));

        uint64_t builtinMask = 0;
        ruleRegFields.clear();
        collectReferencedFields(rule.match, builtinMask, ruleRegFields);

        const uint32_t regStart = static_cast<uint32_t>(m_ruleRegisteredFields.size());
        for (Field f : ruleRegFields) {
            m_ruleRegisteredFields.push_back(f);
        }
        const uint32_t regCount = static_cast<uint32_t>(ruleRegFields.size());

        const uint32_t entryPc = compileExpression(rule.match, localInsns);

        const uint32_t actionStart = static_cast<uint32_t>(m_actionIsTerminal.size());
        const uint8_t flags = ruleRegFields.empty() ? 0U : kRuleFlagHasRegistered;

        for (const RuleAction& action : rule.actions) {
            if (registry.isTerminal(action)) {
                if (terminalScope && !terminalScope->contains(action.type)) {
                    continue;
                }
                m_actionIsTerminal.push_back(1);
                m_actionSlotId.push_back(kInvalidSlotId);
                m_actionPayloads.push_back(action);
                break;
            }
            const QString slot = registry.slotFor(action);
            if (slot.isEmpty()) {
                continue;
            }
            const uint32_t slotId = internSlotFast(slot);
            m_actionIsTerminal.push_back(0);
            m_actionSlotId.push_back(slotId);
            m_actionPayloads.push_back(action);
        }

        const uint32_t actionCount = static_cast<uint32_t>(m_actionIsTerminal.size()) - actionStart;

        m_entryPc.push_back(entryPc);
        m_actionStart.push_back(actionStart);
        m_actionCount.push_back(actionCount);
        m_sourceRuleIndex.push_back(sourceIdx);
        m_builtinFieldMask.push_back(builtinMask);
        m_regFieldStart.push_back(regStart);
        m_regFieldCount.push_back(regCount);
        m_ruleFlags.push_back(flags);
    }
}

bool CompiledRuleTable::evaluateInstruction(const Instruction& insn, const WindowQuery& query) const
{
    const auto kind = static_cast<LeafKind>(insn.kind);
    const auto op = static_cast<Operator>(insn.op);

    switch (kind) {
    case LeafKind::BuiltinBool: {
        const std::optional<bool> subject = Detail::readBuiltinBool(query, static_cast<Field>(insn.field));
        return subject.has_value() && (*subject == (insn.payload != 0));
    }
    case LeafKind::BuiltinInt: {
        const std::optional<int> subject = Detail::readBuiltinInt(query, static_cast<Field>(insn.field));
        if (!subject) {
            return false;
        }
        const int lhs = *subject;
        const int rhs = insn.payload;
        switch (op) {
        case Operator::Equals:
            return lhs == rhs;
        case Operator::GreaterThan:
            return lhs > rhs;
        case Operator::LessThan:
            return lhs < rhs;
        default:
            return false;
        }
    }
    case LeafKind::BuiltinEnum: {
        const std::optional<int> subject = Detail::readBuiltinInt(query, static_cast<Field>(insn.field));
        return subject.has_value() && (*subject == insn.payload);
    }
    case LeafKind::BuiltinString: {
        const QString* subject = Detail::readBuiltinString(query, static_cast<Field>(insn.field));
        if (!subject) {
            return false;
        }
        const uint32_t idx = static_cast<uint32_t>(insn.payload);
        if (m_stringIsAscii[idx] != 0) {
            return Detail::matchAsciiLowerPattern(*subject, op, m_stringPool[idx]);
        }
        return Detail::matchStringGeneral(*subject, op, m_stringPool[idx]);
    }
    case LeafKind::BuiltinRegex: {
        const QString* subject = Detail::readBuiltinString(query, static_cast<Field>(insn.field));
        if (!subject) {
            return false;
        }
        return m_regexPool[static_cast<uint32_t>(insn.payload)]->match(*subject).hasMatch();
    }
    case LeafKind::RegisteredBool:
    case LeafKind::RegisteredInt:
    case LeafKind::RegisteredEnum:
    case LeafKind::RegisteredString:
    case LeafKind::RegisteredRegex: {
        const uint32_t regIdx = static_cast<uint32_t>(insn.field);
        const Field field = m_registeredFields[regIdx];
        const QVariant* subject = nullptr;
        const auto it = query.registeredValues.constFind(field);
        if (it != query.registeredValues.constEnd()) {
            subject = &*it;
        } else if (m_registeredHasDefault[regIdx] != 0) {
            subject = &m_registeredDefaults[regIdx];
        } else {
            return false;
        }
        switch (kind) {
        case LeafKind::RegisteredBool:
            return subject->toBool() == (insn.payload != 0);
        case LeafKind::RegisteredInt: {
            const int lhs = subject->toInt();
            const int rhs = insn.payload;
            switch (op) {
            case Operator::Equals:
                return lhs == rhs;
            case Operator::GreaterThan:
                return lhs > rhs;
            case Operator::LessThan:
                return lhs < rhs;
            default:
                return false;
            }
        }
        case LeafKind::RegisteredEnum:
            return subject->toInt() == insn.payload;
        case LeafKind::RegisteredString: {
            const QString s = subject->toString();
            const uint32_t idx = static_cast<uint32_t>(insn.payload);
            if (m_stringIsAscii[idx] != 0) {
                return Detail::matchAsciiLowerPattern(s, op, m_stringPool[idx]);
            }
            return Detail::matchStringGeneral(s, op, m_stringPool[idx]);
        }
        case LeafKind::RegisteredRegex:
            return m_regexPool[static_cast<uint32_t>(insn.payload)]->match(subject->toString()).hasMatch();
        default:
            return false;
        }
    }
    }
    return false;
}

bool CompiledRuleTable::evaluateRule(uint32_t compiledIndex, const WindowQuery& query) const
{
    Q_ASSERT(compiledIndex < m_entryPc.size());
    if (compiledIndex >= m_entryPc.size()) {
        return false;
    }
    uint32_t pc = m_entryPc[compiledIndex];
    if (pc >= kResultBase) {
        return pc == kResultTrue;
    }
    for (;;) {
        const Instruction& insn = m_instructions[pc];
        const bool matched = evaluateInstruction(insn, query);
        const uint32_t next = matched ? insn.onTrue : insn.onFalse;
        if (next >= kResultBase) {
            return next == kResultTrue;
        }
        pc = next;
    }
}

void CompiledRuleTable::resolveInto(const WindowQuery& query, std::pmr::vector<CompiledSlotHit>& outHits,
                                    bool& outExcluded, const std::function<bool(uint32_t sourceRuleIndex)>& admit) const
{
    outHits.clear();
    outExcluded = false;

    const uint32_t count = static_cast<uint32_t>(m_entryPc.size());
    if (count == 0) {
        return;
    }

    const size_t totalSlots = m_slotNames.size();
    uint64_t filledMask64 = 0;
    std::pmr::vector<uint64_t> filledMaskWide(outHits.get_allocator().resource());
    if (totalSlots > 64U) {
        filledMaskWide.assign((totalSlots + 63U) / 64U, 0ULL);
    }

    const auto markSlotIfUnfilled = [&](uint32_t slotId) -> bool {
        if (totalSlots <= 64U) {
            const uint64_t bit = 1ULL << slotId;
            if ((filledMask64 & bit) != 0ULL) {
                return false;
            }
            filledMask64 |= bit;
            return true;
        }
        const size_t word = slotId / 64U;
        const uint64_t bit = 1ULL << (slotId % 64U);
        if ((filledMaskWide[word] & bit) != 0ULL) {
            return false;
        }
        filledMaskWide[word] |= bit;
        return true;
    };

    for (uint32_t r = 0; r < count; ++r) {
        if (admit && !admit(m_sourceRuleIndex[r])) {
            continue;
        }
        if (!evaluateRule(r, query)) {
            continue;
        }
        const uint32_t start = m_actionStart[r];
        const uint32_t end = start + m_actionCount[r];
        for (uint32_t a = start; a < end; ++a) {
            if (m_actionIsTerminal[a] != 0) {
                outExcluded = true;
                return;
            }
            const uint32_t slotId = m_actionSlotId[a];
            if (markSlotIfUnfilled(slotId)) {
                outHits.push_back(CompiledSlotHit{slotId, a});
            }
        }
    }
}

ResolvedActions CompiledRuleTable::buildResolvedActions(const std::pmr::vector<CompiledSlotHit>& hits,
                                                        bool excluded) const
{
    ResolvedActions result;
    if (excluded) {
        result.markExcluded();
    }
    if (!hits.empty()) {
        result.reserveSlots(static_cast<qsizetype>(hits.size()));
        for (const CompiledSlotHit& hit : hits) {
            result.appendUniqueSlot(m_slotNames[hit.slotId], m_slotHashes[hit.slotId],
                                    m_actionPayloads[hit.actionIndex]);
        }
    }
    return result;
}

ResolvedActions CompiledRuleTable::resolve(const WindowQuery& query) const
{
    if (m_entryPc.empty()) {
        return {};
    }

    std::array<std::byte, 2048> stackBuf;
    std::pmr::monotonic_buffer_resource arena(stackBuf.data(), stackBuf.size());
    std::pmr::vector<CompiledSlotHit> hits(&arena);
    hits.reserve(std::min<size_t>(m_slotNames.size(), 16U));

    bool excluded = false;
    resolveInto(query, hits, excluded);
    return buildResolvedActions(hits, excluded);
}

ResolvedActions CompiledRuleTable::resolveFiltered(const WindowQuery& query, const RuleSet& sourceRules,
                                                   const std::function<bool(const Rule&)>& admit) const
{
    if (m_entryPc.empty()) {
        return {};
    }

    std::array<std::byte, 2048> stackBuf;
    std::pmr::monotonic_buffer_resource arena(stackBuf.data(), stackBuf.size());
    std::pmr::vector<CompiledSlotHit> hits(&arena);
    hits.reserve(std::min<size_t>(m_slotNames.size(), 16U));

    bool excluded = false;
    if (admit) {
        const QList<Rule>& rules = sourceRules.rules();
        resolveInto(query, hits, excluded, [&rules, &admit](uint32_t sourceIdx) {
            const qsizetype idx = static_cast<qsizetype>(sourceIdx);
            Q_ASSERT(idx < rules.size());
            if (idx >= rules.size()) {
                return false;
            }
            return admit(rules.at(idx));
        });
    } else {
        resolveInto(query, hits, excluded);
    }
    return buildResolvedActions(hits, excluded);
}

bool CompiledRuleTable::hasAnyMatch(const WindowQuery& query) const
{
    const uint32_t count = static_cast<uint32_t>(m_entryPc.size());
    for (uint32_t r = 0; r < count; ++r) {
        if (evaluateRule(r, query)) {
            return true;
        }
    }
    return false;
}

bool CompiledRuleTable::hasAnyMatchFiltered(const WindowQuery& query, const RuleSet& sourceRules,
                                            const std::function<bool(const Rule&)>& admit) const
{
    const QList<Rule>& rules = sourceRules.rules();
    const uint32_t count = static_cast<uint32_t>(m_entryPc.size());
    for (uint32_t r = 0; r < count; ++r) {
        if (!evaluateRule(r, query)) {
            continue;
        }
        if (!admit) {
            return true;
        }
        const qsizetype idx = static_cast<qsizetype>(m_sourceRuleIndex[r]);
        Q_ASSERT(idx < rules.size());
        if (idx < rules.size() && admit(rules.at(idx))) {
            return true;
        }
    }
    return false;
}

bool CompiledRuleTable::hasMatchTargetingFields(const WindowQuery& query, const QSet<Field>& fields) const
{
    const uint32_t count = static_cast<uint32_t>(m_entryPc.size());
    if (count == 0 || fields.isEmpty()) {
        return false;
    }

    uint64_t targetBuiltinMask = 0;
    bool hasRegisteredTargets = false;
    for (Field f : fields) {
        if (isBuiltinField(f)) {
            targetBuiltinMask |= (1ULL << static_cast<unsigned>(static_cast<int>(f)));
        } else {
            hasRegisteredTargets = true;
        }
    }

    for (uint32_t r = 0; r < count; ++r) {
        bool targeted = (m_builtinFieldMask[r] & targetBuiltinMask) != 0ULL;
        if (!targeted && hasRegisteredTargets && (m_ruleFlags[r] & kRuleFlagHasRegistered) != 0U) {
            const uint32_t start = m_regFieldStart[r];
            const uint32_t end = start + m_regFieldCount[r];
            for (uint32_t i = start; i < end; ++i) {
                if (fields.contains(m_ruleRegisteredFields[i])) {
                    targeted = true;
                    break;
                }
            }
        }
        if (targeted && evaluateRule(r, query)) {
            return true;
        }
    }
    return false;
}

std::optional<uint32_t> CompiledRuleTable::highestPriorityMatchIndex(const WindowQuery& query) const
{
    const uint32_t count = static_cast<uint32_t>(m_entryPc.size());
    for (uint32_t r = 0; r < count; ++r) {
        if (evaluateRule(r, query)) {
            return m_sourceRuleIndex[r];
        }
    }
    return std::nullopt;
}

std::optional<uint32_t>
CompiledRuleTable::highestPriorityMatchIndex(const WindowQuery& query, const RuleSet& sourceRules,
                                             const std::function<bool(const Rule&)>& filter) const
{
    const QList<Rule>& rules = sourceRules.rules();
    const uint32_t count = static_cast<uint32_t>(m_entryPc.size());
    for (uint32_t r = 0; r < count; ++r) {
        if (filter) {
            const qsizetype idx = static_cast<qsizetype>(m_sourceRuleIndex[r]);
            Q_ASSERT(idx < rules.size());
            if (idx >= rules.size() || !filter(rules.at(idx))) {
                continue;
            }
        }
        if (evaluateRule(r, query)) {
            return m_sourceRuleIndex[r];
        }
    }
    return std::nullopt;
}

} // namespace PhosphorRules
