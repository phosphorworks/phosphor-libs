// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/CompiledSchema.h>

#include <atomic>
#include <bit>
#include <utility>

namespace PhosphorConfig {

namespace {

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

/// Process-wide non-zero generation counter so handles from one CompiledSchema
/// or Store never alias another instance or a move-assigned target.
[[nodiscard]] uint32_t nextGeneration() noexcept
{
    static std::atomic<uint32_t> counter{0};
    uint32_t gen = counter.fetch_add(1U, std::memory_order_relaxed) + 1U;
    while (gen == 0U) {
        gen = counter.fetch_add(1U, std::memory_order_relaxed) + 1U;
    }
    return gen;
}

/// Coerce a key's default QVariant to the type that exportToJson() produces so
/// defaultsToJson() matches exportToJson() on a clean backend.
[[nodiscard]] QVariant coerceDefaultForExport(const KeyDef& def)
{
    const int typeId =
        (def.expectedType != QMetaType::UnknownType) ? static_cast<int>(def.expectedType) : def.defaultValue.typeId();
    switch (typeId) {
    case QMetaType::Bool:
        return def.defaultValue.toBool();
    case QMetaType::Int:
        return def.defaultValue.toInt();
    case QMetaType::UInt:
        return def.defaultValue.toUInt();
    case QMetaType::LongLong:
        return def.defaultValue.toLongLong();
    case QMetaType::ULongLong:
        return def.defaultValue.toULongLong();
    case QMetaType::Double:
    case QMetaType::Float:
        return def.defaultValue.toDouble();
    case QMetaType::QString:
        return def.defaultValue.toString();
    case QMetaType::QColor:
    case QMetaType::QVariantList:
    case QMetaType::QVariantMap:
    case QMetaType::QStringList:
        return def.defaultValue;
    default:
        return def.defaultValue.toString();
    }
}

} // namespace

CompiledSchema::CompiledSchema(const Schema& schema)
{
    compile(schema);
}

CompiledSchema::CompiledSchema(CompiledSchema&& other) noexcept
    : m_groupNames(std::move(other.m_groupNames))
    , m_groupKeyStart(std::move(other.m_groupKeyStart))
    , m_groupKeyCount(std::move(other.m_groupKeyCount))
    , m_keyGroupIndex(std::move(other.m_keyGroupIndex))
    , m_keyNames(std::move(other.m_keyNames))
    , m_expectedTypes(std::move(other.m_expectedTypes))
    , m_effectiveTypes(std::move(other.m_effectiveTypes))
    , m_flags(std::move(other.m_flags))
    , m_defaultInts(std::move(other.m_defaultInts))
    , m_defaultBools(std::move(other.m_defaultBools))
    , m_defaultDoubles(std::move(other.m_defaultDoubles))
    , m_defaultStrings(std::move(other.m_defaultStrings))
    , m_defaultColors(std::move(other.m_defaultColors))
    , m_defaultValues(std::move(other.m_defaultValues))
    , m_canonicalDefaults(std::move(other.m_canonicalDefaults))
    , m_exportDefaults(std::move(other.m_exportDefaults))
    , m_validators(std::move(other.m_validators))
    , m_keyBuckets(std::move(other.m_keyBuckets))
    , m_groupBuckets(std::move(other.m_groupBuckets))
    , m_hashSeed(other.m_hashSeed)
    , m_generation(other.m_generation)
{
    other.clear();
}

CompiledSchema& CompiledSchema::operator=(CompiledSchema&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    m_groupNames = std::move(other.m_groupNames);
    m_groupKeyStart = std::move(other.m_groupKeyStart);
    m_groupKeyCount = std::move(other.m_groupKeyCount);
    m_keyGroupIndex = std::move(other.m_keyGroupIndex);
    m_keyNames = std::move(other.m_keyNames);
    m_expectedTypes = std::move(other.m_expectedTypes);
    m_effectiveTypes = std::move(other.m_effectiveTypes);
    m_flags = std::move(other.m_flags);
    m_defaultInts = std::move(other.m_defaultInts);
    m_defaultBools = std::move(other.m_defaultBools);
    m_defaultDoubles = std::move(other.m_defaultDoubles);
    m_defaultStrings = std::move(other.m_defaultStrings);
    m_defaultColors = std::move(other.m_defaultColors);
    m_defaultValues = std::move(other.m_defaultValues);
    m_canonicalDefaults = std::move(other.m_canonicalDefaults);
    m_exportDefaults = std::move(other.m_exportDefaults);
    m_validators = std::move(other.m_validators);
    m_keyBuckets = std::move(other.m_keyBuckets);
    m_groupBuckets = std::move(other.m_groupBuckets);
    m_hashSeed = other.m_hashSeed;
    m_generation = other.m_generation;
    other.clear();
    return *this;
}

void CompiledSchema::clear() noexcept
{
    m_groupNames.clear();
    m_groupKeyStart.clear();
    m_groupKeyCount.clear();
    m_keyGroupIndex.clear();
    m_keyNames.clear();
    m_expectedTypes.clear();
    m_effectiveTypes.clear();
    m_flags.clear();
    m_defaultInts.clear();
    m_defaultBools.clear();
    m_defaultDoubles.clear();
    m_defaultStrings.clear();
    m_defaultColors.clear();
    m_defaultValues.clear();
    m_canonicalDefaults.clear();
    m_exportDefaults.clear();
    m_validators.clear();
    m_keyBuckets.clear();
    m_groupBuckets.clear();
    m_generation = nextGeneration();
}

void CompiledSchema::compile(const Schema& schema)
{
    clear();

    const size_t numGroups = static_cast<size_t>(schema.groups.size());
    if (numGroups == 0) {
        return;
    }

    size_t totalKeys = 0;
    for (auto git = schema.groups.constBegin(); git != schema.groups.constEnd(); ++git) {
        totalKeys += static_cast<size_t>(git.value().size());
    }

    m_groupNames.reserve(numGroups);
    m_groupKeyStart.reserve(numGroups);
    m_groupKeyCount.reserve(numGroups);

    m_keyGroupIndex.reserve(totalKeys);
    m_keyNames.reserve(totalKeys);
    m_expectedTypes.reserve(totalKeys);
    m_effectiveTypes.reserve(totalKeys);
    m_flags.reserve(totalKeys);
    m_defaultInts.reserve(totalKeys);
    m_defaultBools.reserve(totalKeys);
    m_defaultDoubles.reserve(totalKeys);
    m_defaultStrings.reserve(totalKeys);
    m_defaultColors.reserve(totalKeys);
    m_defaultValues.reserve(totalKeys);
    m_canonicalDefaults.reserve(totalKeys);
    m_exportDefaults.reserve(totalKeys);
    m_validators.reserve(totalKeys);

    const size_t groupBucketCount =
        nextPowerOfTwo((numGroups > kMaxBucketCount / 2U) ? kMaxBucketCount : (numGroups * 2U));
    m_groupBuckets.assign(groupBucketCount, Bucket{});
    const size_t groupMask = groupBucketCount - 1U;

    const size_t keyBucketCount =
        totalKeys == 0 ? 0U : nextPowerOfTwo((totalKeys > kMaxBucketCount / 2U) ? kMaxBucketCount : (totalKeys * 2U));
    m_keyBuckets.assign(keyBucketCount, Bucket{});
    const size_t keyMask = keyBucketCount == 0 ? 0U : (keyBucketCount - 1U);

    for (auto git = schema.groups.constBegin(); git != schema.groups.constEnd(); ++git) {
        const uint32_t groupIdx = static_cast<uint32_t>(m_groupNames.size());
        const QString& group = git.key();
        const QVector<KeyDef>& defs = git.value();
        const uint32_t start = static_cast<uint32_t>(m_keyNames.size());

        m_groupNames.push_back(group);
        m_groupKeyStart.push_back(start);
        m_groupKeyCount.push_back(static_cast<uint32_t>(defs.size()));

        const size_t gHash = qHash(group, m_hashSeed);
        size_t gSlot = gHash & groupMask;
        while (m_groupBuckets[gSlot].index != kInvalidIndex) {
            gSlot = (gSlot + 1U) & groupMask;
        }
        m_groupBuckets[gSlot] = Bucket{gHash, groupIdx};

        for (const KeyDef& def : defs) {
            const uint32_t keyIdx = static_cast<uint32_t>(m_keyNames.size());
            const int effectiveType = (def.expectedType != QMetaType::UnknownType) ? static_cast<int>(def.expectedType)
                                                                                   : def.defaultValue.typeId();
            uint8_t flags = 0;
            if (def.validator) {
                flags |= kFlagHasValidator;
            }
            if (def.expectedType == QMetaType::QVariantMap || def.expectedType == QMetaType::QVariantList) {
                flags |= kFlagIsStructured;
            }

            m_keyGroupIndex.push_back(groupIdx);
            m_keyNames.push_back(def.key);
            m_expectedTypes.push_back(def.expectedType);
            m_effectiveTypes.push_back(effectiveType);
            m_flags.push_back(flags);
            m_defaultInts.push_back(def.defaultValue.toInt());
            m_defaultBools.push_back(def.defaultValue.toBool() ? 1U : 0U);
            m_defaultDoubles.push_back(def.defaultValue.toDouble());
            m_defaultStrings.push_back(def.defaultValue.toString());
            m_defaultColors.push_back(def.defaultValue.value<QColor>());
            m_defaultValues.push_back(def.defaultValue);
            m_canonicalDefaults.push_back(def.validator ? def.validator(def.defaultValue) : def.defaultValue);

            QVariant exportVal = coerceDefaultForExport(def);
            if (def.validator) {
                exportVal = def.validator(exportVal);
            }
            m_exportDefaults.push_back(QJsonValue::fromVariant(exportVal));
            m_validators.push_back(def.validator);

            // Insert into the key lookup table. On duplicate keys, the first
            // declaration wins to match Schema::findKey().
            const size_t kHash = qHashMulti(m_hashSeed, group, def.key);
            size_t kSlot = kHash & keyMask;
            bool duplicate = false;
            while (m_keyBuckets[kSlot].index != kInvalidIndex) {
                if (m_keyBuckets[kSlot].hash == kHash) {
                    const uint32_t existing = m_keyBuckets[kSlot].index;
                    if (m_keyGroupIndex[existing] == groupIdx && m_keyNames[existing] == def.key) {
                        duplicate = true;
                        break;
                    }
                }
                kSlot = (kSlot + 1U) & keyMask;
            }
            if (!duplicate) {
                m_keyBuckets[kSlot] = Bucket{kHash, keyIdx};
            }
        }
    }
}

KeyHandle CompiledSchema::findKey(const QString& group, const QString& key) const noexcept
{
    if (m_keyBuckets.empty()) {
        return {};
    }
    const size_t h = qHashMulti(m_hashSeed, group, key);
    const size_t mask = m_keyBuckets.size() - 1U;
    size_t slot = h & mask;
    while (m_keyBuckets[slot].index != kInvalidIndex) {
        if (m_keyBuckets[slot].hash == h) {
            const uint32_t idx = m_keyBuckets[slot].index;
            if (m_keyNames[idx] == key && m_groupNames[m_keyGroupIndex[idx]] == group) {
                return KeyHandle{idx, m_generation};
            }
        }
        slot = (slot + 1U) & mask;
    }
    return {};
}

GroupHandle CompiledSchema::findGroup(const QString& group) const noexcept
{
    if (m_groupBuckets.empty()) {
        return {};
    }
    const size_t h = qHash(group, m_hashSeed);
    const size_t mask = m_groupBuckets.size() - 1U;
    size_t slot = h & mask;
    while (m_groupBuckets[slot].index != kInvalidIndex) {
        if (m_groupBuckets[slot].hash == h) {
            const uint32_t idx = m_groupBuckets[slot].index;
            if (m_groupNames[idx] == group) {
                return GroupHandle{idx, m_generation};
            }
        }
        slot = (slot + 1U) & mask;
    }
    return {};
}

QVariant CompiledSchema::applyValidator(uint32_t keyIndex, const QVariant& value) const
{
    if (keyIndex >= m_flags.size() || !hasValidator(keyIndex)) {
        return value;
    }
    return m_validators[keyIndex](value);
}

} // namespace PhosphorConfig
