// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorServiceIdle/phosphorserviceidle_export.h>

#include <QString>

#include <cstdint>
#include <span>
#include <vector>

namespace PhosphorServiceIdle {

/// Generational handle identifying one active idle inhibition in IdleStore.
struct IdleInhibitHandle
{
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return generation != 0;
    }

    [[nodiscard]] constexpr bool operator==(const IdleInhibitHandle&) const noexcept = default;
};

/// One step in an idle timeout ladder.
struct IdleStageSpec
{
    QString name;
    int64_t timeoutMs = 0;

    [[nodiscard]] bool operator==(const IdleStageSpec&) const = default;
};

/// Hot per-service idle state packed into 32 bytes.
struct IdleHot
{
    static constexpr uint8_t FlagMonitoringEnabled = 1u << 0;

    int32_t currentStage = 0;
    int32_t stageCount = 0;
    uint32_t activeInhibitionCount = 0;
    uint8_t flags = FlagMonitoringEnabled;
    uint8_t reserved[3] = {0, 0, 0};
    uint64_t ladderGeneration = 0;
    uint64_t stageRevision = 0;
};
static_assert(sizeof(IdleHot) == 32);

/// Result of acquiring or releasing an idle inhibition on IdleStore.
struct IdleInhibitResult
{
    IdleInhibitHandle handle;
    int32_t cookie = 0;
    bool accepted = false;
    bool inhibitedChanged = false;
    bool inhibited = false;
};

/// Pure value-type side-effect plan produced by an IdleStore transition.
struct IdleTransition
{
    bool accepted = false;
    bool stagesChanged = false;
    bool rebuildSources = false;
    bool idled = false;
    bool resumed = false;
    bool currentStageChanged = false;
    int32_t currentStage = 0;
    uint64_t ladderGeneration = 0;
    uint64_t stageRevision = 0;
};

/**
 * @brief QObject-free, Wayland-free state store for multi-stage idle monitoring
 *        and reference-counted idle inhibition.
 *
 * Separates hot idle state (IdleHot) and contiguous stage timeouts from cold
 * stage names. Stores active inhibitions in a generational slot map paired with
 * a dense active-cookie array so steady-state inhibit/release cycles reuse
 * slots without heap allocations. Every ladder or inactivity mutation returns
 * an IdleTransition plan for the QObject/Wayland boundary to execute.
 */
class PHOSPHORSERVICEIDLE_EXPORT IdleStore
{
public:
    IdleStore() = default;
    IdleStore(const IdleStore&) = default;
    IdleStore& operator=(const IdleStore&) = default;
    IdleStore(IdleStore&& other) noexcept;
    IdleStore& operator=(IdleStore&& other) noexcept;
    ~IdleStore() = default;

    [[nodiscard]] const IdleHot& hot() const noexcept
    {
        return m_hot;
    }

    [[nodiscard]] int32_t currentStage() const noexcept
    {
        return m_hot.currentStage;
    }

    [[nodiscard]] int32_t stageCount() const noexcept
    {
        return m_hot.stageCount;
    }

    [[nodiscard]] bool isIdle() const noexcept
    {
        return m_hot.currentStage > 0;
    }

    [[nodiscard]] bool isMonitoringEnabled() const noexcept
    {
        return (m_hot.flags & IdleHot::FlagMonitoringEnabled) != 0;
    }

    [[nodiscard]] bool isInhibited() const noexcept
    {
        return m_hot.activeInhibitionCount > 0;
    }

    [[nodiscard]] uint32_t activeInhibitionCount() const noexcept
    {
        return m_hot.activeInhibitionCount;
    }

    [[nodiscard]] uint64_t ladderGeneration() const noexcept
    {
        return m_hot.ladderGeneration;
    }

    [[nodiscard]] uint64_t stageRevision() const noexcept
    {
        return m_hot.stageRevision;
    }

    [[nodiscard]] std::span<const int64_t> stageTimeoutsMs() const noexcept
    {
        return m_stageTimeoutsMs;
    }

    [[nodiscard]] std::span<const QString> stageNames() const noexcept
    {
        return m_stageNames;
    }

    [[nodiscard]] QString currentStageName() const;

    /// Check whether a generational inhibition handle is currently held.
    [[nodiscard]] bool isInhibitionAlive(IdleInhibitHandle handle) const noexcept;

    /// Filter non-positive timeouts, sort ascending, and replace the ladder if changed.
    [[nodiscard]] IdleTransition setStages(std::span<const IdleStageSpec> stages);

    /// Arm or disarm monitoring; bumps ladderGeneration and resets to active on change.
    [[nodiscard]] IdleTransition setMonitoringEnabled(bool enabled) noexcept;

    /// Advance the ladder when a stage fires for the current ladder generation.
    [[nodiscard]] IdleTransition onStageIdled(uint64_t ladderGeneration, int32_t stageIndex) noexcept;

    /// Reset the ladder to active when any source resumes for the current generation.
    [[nodiscard]] IdleTransition onResumed(uint64_t ladderGeneration) noexcept;

    /// Acquire a new inhibition. Returns a generational handle and a unique positive cookie.
    [[nodiscard]] IdleInhibitResult inhibit();

    /// Release an inhibition by generational handle.
    [[nodiscard]] IdleInhibitResult release(IdleInhibitHandle handle) noexcept;

    /// Release an inhibition by its positive cookie.
    [[nodiscard]] IdleInhibitResult releaseCookie(int32_t cookie) noexcept;

private:
    static constexpr uint32_t kInvalidSlot = 0xFFFFFFFFu;

    struct InhibitSlot
    {
        uint32_t generation = 0;
        uint32_t nextFree = kInvalidSlot;
        uint32_t densePos = 0;
        uint8_t alive = 0;
        uint8_t reserved[3] = {0, 0, 0};
    };
    static_assert(sizeof(InhibitSlot) == 16);

    static uint64_t nextNonZeroGeneration(uint64_t& counter) noexcept;
    static uint32_t nextNonZeroGeneration32(uint32_t& counter) noexcept;
    void setFlag(uint8_t flag, bool on) noexcept;
    IdleInhibitResult releaseSlot(uint32_t slotIndex) noexcept;

    IdleHot m_hot;
    std::vector<int64_t> m_stageTimeoutsMs;
    std::vector<QString> m_stageNames;
    std::vector<size_t> m_scratchOrder;
    std::vector<int64_t> m_scratchTimeoutsMs;
    std::vector<QString> m_scratchNames;

    std::vector<InhibitSlot> m_inhibitSlots;
    std::vector<int32_t> m_activeCookies;
    std::vector<uint32_t> m_activeSlotIndices;
    uint32_t m_freeHead = kInvalidSlot;
    int32_t m_nextCookie = 1;
};

} // namespace PhosphorServiceIdle
