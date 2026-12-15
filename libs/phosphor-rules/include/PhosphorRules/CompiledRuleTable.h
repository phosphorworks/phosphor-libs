// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QHashFunctions>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <vector>

#include "MatchTypes.h"
#include "RuleAction.h"
#include "RuleSet.h"
#include "WindowQuery.h"
#include "phosphorrules_export.h"

namespace PhosphorRules {

class CompiledRuleTable;

/**
 * @brief Resolution output holding the winning action for each filled slot.
 *
 * The evaluator walks matching rules in descending priority. The first action
 * for a given slot fills that slot, and later actions for the same slot do not
 * replace it. Actions in different slots stack.
 *
 * A slot becomes filled when an action lands in it, even when its params are
 * empty. Calling @ref slot returns an engaged optional for a filled slot and
 * @c std::nullopt for an unfilled slot.
 */
class PHOSPHORRULES_EXPORT ResolvedActions
{
public:
    /// True if a matching rule filled @p slot.
    bool hasSlot(const QString& slot) const;

    /// Returns the winning action for @p slot, or nullopt if the slot is unfilled.
    /// A filled slot can carry empty params and still differs from an unfilled slot.
    std::optional<RuleAction> slot(const QString& slot) const;

    /// True if an in-scope terminal exclusion action matched.
    bool isExcluded() const noexcept
    {
        return m_excluded;
    }

    /// True if no slot is filled and no terminal action matched.
    bool isEmpty() const noexcept
    {
        return m_slots.isEmpty() && !m_excluded;
    }

    /// Returns all filled slot ids in sorted order.
    QStringList filledSlots() const;

    // ── Accumulation API ──

    /// Records @p action into @p slot when the slot is unfilled.
    /// Returns true if it filled the slot, or false if the slot was already filled.
    bool fillSlot(const QString& slot, const RuleAction& action);

    /// Marks the result as excluded by an in-scope terminal action.
    void markExcluded() noexcept
    {
        m_excluded = true;
    }

    bool operator==(const ResolvedActions& other) const;
    bool operator!=(const ResolvedActions& other) const
    {
        return !(*this == other);
    }

private:
    friend class CompiledRuleTable;

    struct SlotEntry
    {
        QString slot;
        size_t slotHash = 0;
        RuleAction action;
    };

    void reserveSlots(qsizetype count);
    void appendUniqueSlot(const QString& slot, size_t hash, const RuleAction& action);

    QList<SlotEntry> m_slots;
    bool m_excluded = false;
};

/**
 * @brief Generational handle referencing an entry in a RuleMatchCache.
 *
 * Combines a 32-bit slot index with a 32-bit generation counter so stale
 * handles fail lookup safely after eviction, removal, or cache reset.
 */
struct PHOSPHORRULES_EXPORT RuleCacheHandle
{
    static constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

    uint32_t index = kInvalidIndex;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return index != kInvalidIndex;
    }

    constexpr bool operator==(const RuleCacheHandle&) const noexcept = default;
};

/**
 * @brief Bounded data-oriented match cache backed by a generational slot map.
 *
 * Separates hot lookup tables (key hashes, keys, slot indices, intrusive FIFO
 * links, open-addressing buckets) from cold @ref ResolvedActions payloads.
 * Lookup, insertion, targeted eviction, and oldest-entry FIFO eviction run in
 * O(1) time. Linear-probing buckets use backward-shift deletion so steady-state
 * churn accumulates no tombstones and performs zero container heap allocations
 * after capacity warm-up.
 */
class PHOSPHORRULES_EXPORT RuleMatchCache
{
public:
    static constexpr uint32_t kDefaultMaxEntries = 4096;

    explicit RuleMatchCache(uint32_t maxEntries = kDefaultMaxEntries);
    ~RuleMatchCache() = default;

    RuleMatchCache(const RuleMatchCache&) = delete;
    RuleMatchCache& operator=(const RuleMatchCache&) = delete;
    RuleMatchCache(RuleMatchCache&& other) noexcept;
    RuleMatchCache& operator=(RuleMatchCache&& other) noexcept;

    /// Pre-reserve dense, slot, and bucket capacity for @p count entries.
    void reserve(uint32_t count);

    /// Insert or update @p key with @p actions. Evicts the oldest entry in O(1)
    /// when inserting a new key at capacity. Returns the live handle, or an
    /// invalid handle when maxEntries() is 0.
    RuleCacheHandle insert(const QString& key, const ResolvedActions& actions);

    /// Look up @p key and return its cached actions, or nullptr on miss.
    [[nodiscard]] const ResolvedActions* find(const QString& key) const noexcept
    {
        if (m_denseToSlot.empty() || m_buckets.empty()) {
            return nullptr;
        }
        const size_t hash = qHash(key, m_hashSeed);
        const size_t mask = m_buckets.size() - 1U;
        size_t idx = hash & mask;
        while (m_buckets[idx].slotIndex != kInvalidIndex) {
            if (m_buckets[idx].hash == hash) {
                const uint32_t dense = m_slots[m_buckets[idx].slotIndex].denseIndex;
                if (m_keys[dense] == key) {
                    return &m_coldActions[dense];
                }
            }
            idx = (idx + 1U) & mask;
        }
        return nullptr;
    }

    /// Look up @p key and return its generational handle, or invalid on miss.
    [[nodiscard]] RuleCacheHandle lookupHandle(const QString& key) const noexcept;

    /// Read cached actions by generational handle, or nullptr if stale.
    [[nodiscard]] const ResolvedActions* get(RuleCacheHandle handle) const noexcept;

    /// True when @p handle refers to a currently live cache entry.
    [[nodiscard]] bool isValid(RuleCacheHandle handle) const noexcept;

    /// Evict @p key in O(1) if present. Returns true if an entry was removed.
    bool evict(const QString& key) noexcept;

    /// Evict by generational handle in O(1). Returns false if stale.
    bool evict(RuleCacheHandle handle) noexcept;

    /// Remove all entries while retaining allocated storage capacity.
    void clear() noexcept;

    [[nodiscard]] int size() const noexcept
    {
        return static_cast<int>(m_denseToSlot.size());
    }

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return m_denseToSlot.empty();
    }

    [[nodiscard]] uint32_t maxEntries() const noexcept
    {
        return m_maxEntries;
    }

private:
    static constexpr uint32_t kInvalidIndex = RuleCacheHandle::kInvalidIndex;

    struct Slot
    {
        uint32_t denseIndex = kInvalidIndex;
        uint32_t generation = 1;
    };

    struct Bucket
    {
        size_t hash = 0;
        uint32_t slotIndex = kInvalidIndex;
    };

    void ensureInsertCapacity();
    void growBuckets(size_t newBucketCount);
    [[nodiscard]] size_t findBucket(const QString& key, size_t hash) const noexcept;
    void insertBucket(size_t hash, uint32_t slotIndex) noexcept;
    void eraseBucketAt(size_t pos) noexcept;
    void linkTail(uint32_t slotIndex) noexcept;
    void unlinkFifo(uint32_t slotIndex) noexcept;
    void moveToTail(uint32_t slotIndex) noexcept;
    void removeSlot(uint32_t slotIndex) noexcept;
    void evictOldest() noexcept;

    // Hot tables
    std::vector<size_t> m_hashes;
    std::vector<QString> m_keys;
    std::vector<uint32_t> m_denseToSlot;
    std::vector<Slot> m_slots;
    std::vector<uint32_t> m_freeSlots;
    std::vector<uint32_t> m_fifoPrev;
    std::vector<uint32_t> m_fifoNext;
    std::vector<Bucket> m_buckets;

    // Cold table
    std::vector<ResolvedActions> m_coldActions;

    size_t m_hashSeed = QHashSeed::globalSeed();
    uint32_t m_fifoHead = kInvalidIndex;
    uint32_t m_fifoTail = kInvalidIndex;
    uint32_t m_maxEntries = kDefaultMaxEntries;
};

/**
 * @brief Flat short-circuit bytecode and SoA table compiled from a RuleSet.
 *
 * Compiles enabled rules in descending priority with stable list-order ties.
 * Stores contiguous 16-byte leaf instructions with direct true and false jump
 * targets, per-rule 64-bit built-in field bitmasks, and pre-resolved action
 * tables with interned integer slot IDs.
 *
 * This is a QObject-free value type. @ref resolveInto writes hits into a
 * caller-supplied @c std::pmr::vector with zero heap allocations in steady
 * state.
 */
class PHOSPHORRULES_EXPORT CompiledRuleTable
{
public:
    /// Sentinel jump target meaning the compiled match expression evaluated false.
    static constexpr uint32_t kResultFalse = std::numeric_limits<uint32_t>::max() - 1;
    /// Sentinel jump target meaning the compiled match expression evaluated true.
    static constexpr uint32_t kResultTrue = std::numeric_limits<uint32_t>::max();
    static constexpr uint32_t kResultBase = kResultFalse;

    /// One winning slot hit returned by @ref resolveInto.
    struct CompiledSlotHit
    {
        uint32_t slotId = 0;
        uint32_t actionIndex = 0;

        constexpr bool operator==(const CompiledSlotHit&) const noexcept = default;
    };

    CompiledRuleTable() = default;
    ~CompiledRuleTable() = default;

    /// Compile all enabled rules from @p ruleSet under @p terminalScope.
    /// Reuses internal buffer capacities across recompiles.
    void compile(const RuleSet& ruleSet, const std::optional<QSet<QString>>& terminalScope = std::nullopt);

    /// Drop all compiled state while retaining allocated buffer capacities.
    void clear() noexcept;

    /// Evaluate the compiled match expression of compiled rule @p compiledIndex.
    [[nodiscard]] bool evaluateRule(uint32_t compiledIndex, const WindowQuery& query) const;

    /// Resolve @p query into @p outHits and @p outExcluded using caller memory.
    /// Steady-state non-regex evaluation performs zero heap allocations when
    /// @p outHits holds enough capacity for 64 or fewer slots. When
    /// @ref slotCount exceeds 64, supply a scratch memory resource on
    /// @p outHits to back the wide slot bitset without heap allocations.
    void resolveInto(const WindowQuery& query, std::pmr::vector<CompiledSlotHit>& outHits, bool& outExcluded,
                     const std::function<bool(uint32_t sourceRuleIndex)>& admit = {}) const;

    /// Resolve @p query against all compiled rules into a @ref ResolvedActions value.
    [[nodiscard]] ResolvedActions resolve(const WindowQuery& query) const;

    /// Resolve @p query while admitting only rules accepted by @p admit.
    /// @p sourceRules must be the @ref RuleSet this table was compiled from.
    [[nodiscard]] ResolvedActions resolveFiltered(const WindowQuery& query, const RuleSet& sourceRules,
                                                  const std::function<bool(const Rule&)>& admit) const;

    /// True if any compiled enabled rule matches @p query.
    [[nodiscard]] bool hasAnyMatch(const WindowQuery& query) const;

    /// True if any compiled enabled rule matches @p query and passes @p admit.
    [[nodiscard]] bool hasAnyMatchFiltered(const WindowQuery& query, const RuleSet& sourceRules,
                                           const std::function<bool(const Rule&)>& admit) const;

    /// True if any compiled enabled rule both references one of @p fields and
    /// matches @p query. Uses the per-rule built-in bitmask to skip non-matching
    /// rules without touching their expression bytecode.
    [[nodiscard]] bool hasMatchTargetingFields(const WindowQuery& query, const QSet<Field>& fields) const;

    /// Source rule index of the highest-priority enabled rule matching @p query,
    /// or nullopt if no rule matches.
    [[nodiscard]] std::optional<uint32_t> highestPriorityMatchIndex(const WindowQuery& query) const;

    /// Source rule index of the highest-priority enabled rule matching @p query
    /// and passing @p filter, or nullopt if none qualifies.
    [[nodiscard]] std::optional<uint32_t>
    highestPriorityMatchIndex(const WindowQuery& query, const RuleSet& sourceRules,
                              const std::function<bool(const Rule&)>& filter) const;

    // ── Read-only table inspection ──

    [[nodiscard]] uint32_t ruleCount() const noexcept
    {
        return static_cast<uint32_t>(m_entryPc.size());
    }

    [[nodiscard]] uint32_t instructionCount() const noexcept
    {
        return static_cast<uint32_t>(m_instructions.size());
    }

    [[nodiscard]] uint32_t slotCount() const noexcept
    {
        return static_cast<uint32_t>(m_slotNames.size());
    }

    [[nodiscard]] uint32_t sourceRuleIndex(uint32_t compiledIndex) const noexcept
    {
        return m_sourceRuleIndex[compiledIndex];
    }

    [[nodiscard]] uint64_t builtinFieldMask(uint32_t compiledIndex) const noexcept
    {
        return m_builtinFieldMask[compiledIndex];
    }

    [[nodiscard]] const QString& slotName(uint32_t slotId) const noexcept
    {
        return m_slotNames[slotId];
    }

    [[nodiscard]] size_t slotHash(uint32_t slotId) const noexcept
    {
        return m_slotHashes[slotId];
    }

    [[nodiscard]] const RuleAction& actionAt(uint32_t actionIndex) const noexcept
    {
        return m_actionPayloads[actionIndex];
    }

private:
    enum class LeafKind : uint8_t {
        BuiltinBool = 0,
        BuiltinInt = 1,
        BuiltinEnum = 2,
        BuiltinString = 3,
        BuiltinRegex = 4,
        RegisteredBool = 5,
        RegisteredInt = 6,
        RegisteredEnum = 7,
        RegisteredString = 8,
        RegisteredRegex = 9,
    };

    static constexpr uint8_t kRuleFlagHasRegistered = 1U << 0;

    struct Instruction
    {
        uint32_t onTrue = kResultFalse;
        uint32_t onFalse = kResultFalse;
        int32_t payload = 0;
        int16_t field = 0;
        uint8_t kind = 0;
        uint8_t op = 0;
    };
    static_assert(sizeof(Instruction) == 16, "CompiledRuleTable::Instruction must stay 16 bytes");

    uint32_t compileExpression(const MatchExpression& expr, std::vector<Instruction>& localInsns);
    uint32_t compileNode(const MatchExpression& expr, uint32_t trueTarget, uint32_t falseTarget,
                         std::vector<Instruction>& localInsns);
    uint32_t compileLeaf(const MatchExpression& expr, uint32_t trueTarget, uint32_t falseTarget,
                         std::vector<Instruction>& localInsns);
    int16_t internRegisteredField(Field field);
    void collectReferencedFields(const MatchExpression& expr, uint64_t& builtinMask,
                                 std::vector<Field>& registeredOut) const;
    [[nodiscard]] bool evaluateInstruction(const Instruction& insn, const WindowQuery& query) const;
    [[nodiscard]] ResolvedActions buildResolvedActions(const std::pmr::vector<CompiledSlotHit>& hits,
                                                       bool excluded) const;

    // Hot per-rule SoA tables (descending priority, stable list-order)
    std::vector<uint32_t> m_entryPc;
    std::vector<uint32_t> m_actionStart;
    std::vector<uint32_t> m_actionCount;
    std::vector<uint32_t> m_sourceRuleIndex;
    std::vector<uint64_t> m_builtinFieldMask;
    std::vector<uint32_t> m_regFieldStart;
    std::vector<uint32_t> m_regFieldCount;
    std::vector<uint8_t> m_ruleFlags;

    // Flat bytecode instruction stream
    std::vector<Instruction> m_instructions;

    // Flat referenced registered-field slices per rule
    std::vector<Field> m_ruleRegisteredFields;

    // Hot compiled action SoA tables
    std::vector<uint8_t> m_actionIsTerminal;
    std::vector<uint32_t> m_actionSlotId;

    // Cold compiled pools
    std::vector<QString> m_stringPool;
    std::vector<uint8_t> m_stringIsAscii;
    std::vector<std::shared_ptr<QRegularExpression>> m_regexPool;
    std::vector<Field> m_registeredFields;
    std::vector<QVariant> m_registeredDefaults;
    std::vector<uint8_t> m_registeredHasDefault;
    std::vector<QString> m_slotNames;
    std::vector<size_t> m_slotHashes;
    std::vector<RuleAction> m_actionPayloads;
};

} // namespace PhosphorRules
