// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorconfig_export.h"

#include <PhosphorConfig/Schema.h>

#include <QColor>
#include <QHashFunctions>
#include <QJsonValue>
#include <QMetaType>
#include <QString>
#include <QVariant>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace PhosphorConfig {

/**
 * @brief Generational handle addressing one declared key in a CompiledSchema.
 *
 * Combines a 32-bit dense key index with a 32-bit schema generation so stale
 * handles fail lookup safely after recompilation.
 */
struct PHOSPHORCONFIG_EXPORT KeyHandle
{
    static constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

    uint32_t index = kInvalidIndex;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return index != kInvalidIndex && generation != 0U;
    }

    constexpr bool operator==(const KeyHandle&) const noexcept = default;
};

/**
 * @brief Generational handle addressing one declared group in a CompiledSchema.
 */
struct PHOSPHORCONFIG_EXPORT GroupHandle
{
    static constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

    uint32_t index = kInvalidIndex;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return index != kInvalidIndex && generation != 0U;
    }

    constexpr bool operator==(const GroupHandle&) const noexcept = default;
};

/**
 * @brief Flat Structure-of-Arrays compiled index over a declarative Schema.
 *
 * Replaces per-read QMap lookups and linear QVector scans with O(1)
 * open-addressing hash tables and contiguous hot/cold column arrays.
 * Pre-computes scalar defaults, canonical defaults, and export defaults once
 * at compile time.
 *
 * Move-only QObject-free type. Steady-state lookups perform zero heap allocations.
 */
class PHOSPHORCONFIG_EXPORT CompiledSchema
{
public:
    CompiledSchema() = default;
    explicit CompiledSchema(const Schema& schema);
    ~CompiledSchema() = default;

    CompiledSchema(const CompiledSchema&) = delete;
    CompiledSchema& operator=(const CompiledSchema&) = delete;
    CompiledSchema(CompiledSchema&& other) noexcept;
    CompiledSchema& operator=(CompiledSchema&& other) noexcept;

    /// Compile @p schema into flat SoA tables and O(1) lookup indices.
    /// Increments the schema generation so prior handles become stale.
    void compile(const Schema& schema);

    /// Clear all compiled entries and bump generation while retaining capacity.
    void clear() noexcept;

    /// Look up the handle for (@p group, @p key) in O(1), or invalid if undeclared.
    [[nodiscard]] KeyHandle findKey(const QString& group, const QString& key) const noexcept;

    /// Look up the handle for @p group in O(1), or invalid if undeclared.
    [[nodiscard]] GroupHandle findGroup(const QString& group) const noexcept;

    [[nodiscard]] bool isValid(KeyHandle handle) const noexcept
    {
        return handle.isValid() && handle.generation == m_generation && handle.index < m_keyNames.size();
    }

    [[nodiscard]] bool isValid(GroupHandle handle) const noexcept
    {
        return handle.isValid() && handle.generation == m_generation && handle.index < m_groupNames.size();
    }

    [[nodiscard]] uint32_t generation() const noexcept
    {
        return m_generation;
    }

    [[nodiscard]] uint32_t groupCount() const noexcept
    {
        return static_cast<uint32_t>(m_groupNames.size());
    }

    [[nodiscard]] uint32_t keyCount() const noexcept
    {
        return static_cast<uint32_t>(m_keyNames.size());
    }

    // ── Group table accessors (valid index < groupCount()) ──

    [[nodiscard]] const QString& groupName(uint32_t groupIndex) const noexcept
    {
        return m_groupNames[groupIndex];
    }

    [[nodiscard]] uint32_t groupKeyStart(uint32_t groupIndex) const noexcept
    {
        return m_groupKeyStart[groupIndex];
    }

    [[nodiscard]] uint32_t groupKeyCount(uint32_t groupIndex) const noexcept
    {
        return m_groupKeyCount[groupIndex];
    }

    // ── Hot key table accessors (valid index < keyCount()) ──

    [[nodiscard]] uint32_t keyGroupIndex(uint32_t keyIndex) const noexcept
    {
        return m_keyGroupIndex[keyIndex];
    }

    [[nodiscard]] const QString& keyGroupName(uint32_t keyIndex) const noexcept
    {
        return m_groupNames[m_keyGroupIndex[keyIndex]];
    }

    [[nodiscard]] const QString& keyName(uint32_t keyIndex) const noexcept
    {
        return m_keyNames[keyIndex];
    }

    [[nodiscard]] QMetaType::Type expectedType(uint32_t keyIndex) const noexcept
    {
        return m_expectedTypes[keyIndex];
    }

    [[nodiscard]] int effectiveTypeId(uint32_t keyIndex) const noexcept
    {
        return m_effectiveTypes[keyIndex];
    }

    [[nodiscard]] bool hasValidator(uint32_t keyIndex) const noexcept
    {
        return (m_flags[keyIndex] & kFlagHasValidator) != 0U;
    }

    [[nodiscard]] bool isStructured(uint32_t keyIndex) const noexcept
    {
        return (m_flags[keyIndex] & kFlagIsStructured) != 0U;
    }

    [[nodiscard]] int defaultInt(uint32_t keyIndex) const noexcept
    {
        return m_defaultInts[keyIndex];
    }

    [[nodiscard]] bool defaultBool(uint32_t keyIndex) const noexcept
    {
        return m_defaultBools[keyIndex] != 0U;
    }

    [[nodiscard]] double defaultDouble(uint32_t keyIndex) const noexcept
    {
        return m_defaultDoubles[keyIndex];
    }

    // ── Cold key table accessors (valid index < keyCount()) ──

    [[nodiscard]] const QString& defaultString(uint32_t keyIndex) const noexcept
    {
        return m_defaultStrings[keyIndex];
    }

    [[nodiscard]] const QColor& defaultColor(uint32_t keyIndex) const noexcept
    {
        return m_defaultColors[keyIndex];
    }

    [[nodiscard]] const QVariant& defaultValue(uint32_t keyIndex) const noexcept
    {
        return m_defaultValues[keyIndex];
    }

    [[nodiscard]] const QVariant& canonicalDefault(uint32_t keyIndex) const noexcept
    {
        return m_canonicalDefaults[keyIndex];
    }

    [[nodiscard]] const QJsonValue& exportDefault(uint32_t keyIndex) const noexcept
    {
        return m_exportDefaults[keyIndex];
    }

    [[nodiscard]] const std::function<QVariant(const QVariant&)>& validator(uint32_t keyIndex) const noexcept
    {
        return m_validators[keyIndex];
    }

    /// Apply the key's validator if present, otherwise return @p value unchanged.
    [[nodiscard]] QVariant applyValidator(uint32_t keyIndex, const QVariant& value) const;

private:
    static constexpr uint32_t kInvalidIndex = KeyHandle::kInvalidIndex;
    static constexpr uint8_t kFlagHasValidator = 1U << 0;
    static constexpr uint8_t kFlagIsStructured = 1U << 1;

    struct Bucket
    {
        size_t hash = 0;
        uint32_t index = kInvalidIndex;
    };

    // Hot group SoA tables
    std::vector<QString> m_groupNames;
    std::vector<uint32_t> m_groupKeyStart;
    std::vector<uint32_t> m_groupKeyCount;

    // Hot key SoA tables
    std::vector<uint32_t> m_keyGroupIndex;
    std::vector<QString> m_keyNames;
    std::vector<QMetaType::Type> m_expectedTypes;
    std::vector<int> m_effectiveTypes;
    std::vector<uint8_t> m_flags;
    std::vector<int> m_defaultInts;
    std::vector<uint8_t> m_defaultBools;
    std::vector<double> m_defaultDoubles;

    // Cold key SoA tables
    std::vector<QString> m_defaultStrings;
    std::vector<QColor> m_defaultColors;
    std::vector<QVariant> m_defaultValues;
    std::vector<QVariant> m_canonicalDefaults;
    std::vector<QJsonValue> m_exportDefaults;
    std::vector<std::function<QVariant(const QVariant&)>> m_validators;

    // Open-addressing hash indices (power of two, load factor <= 0.5)
    std::vector<Bucket> m_keyBuckets;
    std::vector<Bucket> m_groupBuckets;

    size_t m_hashSeed = QHashSeed::globalSeed();
    uint32_t m_generation = 0;
};

} // namespace PhosphorConfig
