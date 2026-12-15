// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorServiceIdle/IdleStore.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace PhosphorServiceIdle {

IdleStore::IdleStore(IdleStore&& other) noexcept
    : m_hot(std::exchange(other.m_hot, IdleHot{}))
    , m_stageTimeoutsMs(std::move(other.m_stageTimeoutsMs))
    , m_stageNames(std::move(other.m_stageNames))
    , m_scratchOrder(std::move(other.m_scratchOrder))
    , m_scratchTimeoutsMs(std::move(other.m_scratchTimeoutsMs))
    , m_scratchNames(std::move(other.m_scratchNames))
    , m_inhibitSlots(std::move(other.m_inhibitSlots))
    , m_activeCookies(std::move(other.m_activeCookies))
    , m_activeSlotIndices(std::move(other.m_activeSlotIndices))
    , m_freeHead(std::exchange(other.m_freeHead, kInvalidSlot))
    , m_nextCookie(std::exchange(other.m_nextCookie, 1))
{
    other.m_stageTimeoutsMs.clear();
    other.m_stageNames.clear();
    other.m_scratchOrder.clear();
    other.m_scratchTimeoutsMs.clear();
    other.m_scratchNames.clear();
    other.m_inhibitSlots.clear();
    other.m_activeCookies.clear();
    other.m_activeSlotIndices.clear();
}

IdleStore& IdleStore::operator=(IdleStore&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    m_hot = std::exchange(other.m_hot, IdleHot{});
    m_stageTimeoutsMs = std::move(other.m_stageTimeoutsMs);
    m_stageNames = std::move(other.m_stageNames);
    m_scratchOrder = std::move(other.m_scratchOrder);
    m_scratchTimeoutsMs = std::move(other.m_scratchTimeoutsMs);
    m_scratchNames = std::move(other.m_scratchNames);
    m_inhibitSlots = std::move(other.m_inhibitSlots);
    m_activeCookies = std::move(other.m_activeCookies);
    m_activeSlotIndices = std::move(other.m_activeSlotIndices);
    m_freeHead = std::exchange(other.m_freeHead, kInvalidSlot);
    m_nextCookie = std::exchange(other.m_nextCookie, 1);

    other.m_stageTimeoutsMs.clear();
    other.m_stageNames.clear();
    other.m_scratchOrder.clear();
    other.m_scratchTimeoutsMs.clear();
    other.m_scratchNames.clear();
    other.m_inhibitSlots.clear();
    other.m_activeCookies.clear();
    other.m_activeSlotIndices.clear();
    return *this;
}

uint64_t IdleStore::nextNonZeroGeneration(uint64_t& counter) noexcept
{
    ++counter;
    if (counter == 0) {
        ++counter;
    }
    return counter;
}

uint32_t IdleStore::nextNonZeroGeneration32(uint32_t& counter) noexcept
{
    ++counter;
    if (counter == 0) {
        ++counter;
    }
    return counter;
}

void IdleStore::setFlag(uint8_t flag, bool on) noexcept
{
    if (on) {
        m_hot.flags |= flag;
    } else {
        m_hot.flags &= static_cast<uint8_t>(~flag);
    }
}

QString IdleStore::currentStageName() const
{
    if (m_hot.currentStage <= 0) {
        return {};
    }
    const auto idx = static_cast<size_t>(m_hot.currentStage - 1);
    if (idx >= m_stageNames.size()) {
        return {};
    }
    return m_stageNames[idx];
}

bool IdleStore::isInhibitionAlive(IdleInhibitHandle handle) const noexcept
{
    if (!handle.isValid() || handle.index >= m_inhibitSlots.size()) {
        return false;
    }
    const InhibitSlot& slot = m_inhibitSlots[handle.index];
    return slot.alive != 0 && slot.generation == handle.generation;
}

IdleTransition IdleStore::setStages(std::span<const IdleStageSpec> stages)
{
    IdleTransition tx;
    m_scratchOrder.clear();
    const size_t maxStages = static_cast<size_t>(std::numeric_limits<int32_t>::max() - 1);
    for (size_t i = 0; i < stages.size() && m_scratchOrder.size() < maxStages; ++i) {
        if (stages[i].timeoutMs > 0) {
            m_scratchOrder.push_back(i);
        }
    }

    std::stable_sort(m_scratchOrder.begin(), m_scratchOrder.end(), [&stages](size_t a, size_t b) {
        return stages[a].timeoutMs < stages[b].timeoutMs;
    });

    bool unchanged = (m_scratchOrder.size() == m_stageTimeoutsMs.size());
    if (unchanged) {
        for (size_t i = 0; i < m_scratchOrder.size(); ++i) {
            const IdleStageSpec& spec = stages[m_scratchOrder[i]];
            if (spec.timeoutMs != m_stageTimeoutsMs[i] || spec.name != m_stageNames[i]) {
                unchanged = false;
                break;
            }
        }
    }
    if (unchanged) {
        return tx;
    }

    m_scratchTimeoutsMs.clear();
    m_scratchNames.clear();
    m_scratchTimeoutsMs.reserve(m_scratchOrder.size());
    m_scratchNames.reserve(m_scratchOrder.size());
    for (size_t idx : m_scratchOrder) {
        m_scratchTimeoutsMs.push_back(stages[idx].timeoutMs);
        m_scratchNames.push_back(stages[idx].name);
    }

    m_stageTimeoutsMs.swap(m_scratchTimeoutsMs);
    m_stageNames.swap(m_scratchNames);
    m_scratchTimeoutsMs.clear();
    m_scratchNames.clear();

    m_hot.stageCount = static_cast<int32_t>(m_stageTimeoutsMs.size());
    const uint64_t nextLadderGen = nextNonZeroGeneration(m_hot.ladderGeneration);
    const uint64_t nextStageRev = nextNonZeroGeneration(m_hot.stageRevision);
    const bool wasIdle = (m_hot.currentStage != 0);
    m_hot.currentStage = 0;

    tx.accepted = true;
    tx.stagesChanged = true;
    tx.rebuildSources = true;
    tx.resumed = wasIdle;
    tx.currentStageChanged = wasIdle;
    tx.currentStage = 0;
    tx.ladderGeneration = nextLadderGen;
    tx.stageRevision = nextStageRev;
    return tx;
}

IdleTransition IdleStore::setMonitoringEnabled(bool enabled) noexcept
{
    IdleTransition tx;
    if (enabled == isMonitoringEnabled()) {
        return tx;
    }

    setFlag(IdleHot::FlagMonitoringEnabled, enabled);
    const uint64_t nextLadderGen = nextNonZeroGeneration(m_hot.ladderGeneration);
    const bool wasIdle = (m_hot.currentStage != 0);
    m_hot.currentStage = 0;

    tx.accepted = true;
    tx.rebuildSources = true;
    tx.resumed = wasIdle;
    tx.currentStageChanged = wasIdle;
    tx.currentStage = 0;
    tx.ladderGeneration = nextLadderGen;
    tx.stageRevision = m_hot.stageRevision;
    return tx;
}

IdleTransition IdleStore::onStageIdled(uint64_t ladderGeneration, int32_t stageIndex) noexcept
{
    IdleTransition tx;
    if (!isMonitoringEnabled() || ladderGeneration == 0 || ladderGeneration != m_hot.ladderGeneration || stageIndex < 0
        || stageIndex >= m_hot.stageCount) {
        return tx;
    }

    const int32_t nextStage = stageIndex + 1;
    if (nextStage <= m_hot.currentStage) {
        return tx;
    }

    m_hot.currentStage = nextStage;
    tx.accepted = true;
    tx.idled = true;
    tx.currentStageChanged = true;
    tx.currentStage = nextStage;
    tx.ladderGeneration = m_hot.ladderGeneration;
    tx.stageRevision = m_hot.stageRevision;
    return tx;
}

IdleTransition IdleStore::onResumed(uint64_t ladderGeneration) noexcept
{
    IdleTransition tx;
    if (ladderGeneration == 0 || ladderGeneration != m_hot.ladderGeneration || m_hot.currentStage == 0) {
        return tx;
    }

    m_hot.currentStage = 0;
    tx.accepted = true;
    tx.resumed = true;
    tx.currentStageChanged = true;
    tx.currentStage = 0;
    tx.ladderGeneration = m_hot.ladderGeneration;
    tx.stageRevision = m_hot.stageRevision;
    return tx;
}

IdleInhibitResult IdleStore::inhibit()
{
    IdleInhibitResult result;
    result.inhibited = isInhibited();
    if (m_nextCookie <= 0) {
        return result;
    }

    const bool reuseFree = (m_freeHead != kInvalidSlot);
    if (!reuseFree && m_inhibitSlots.size() >= kInvalidSlot) {
        return result;
    }

    // Reserve dense arrays before mutating slot/free-list/cookie state.
    m_activeCookies.reserve(m_activeCookies.size() + 1);
    m_activeSlotIndices.reserve(m_activeSlotIndices.size() + 1);

    uint32_t slotIndex = kInvalidSlot;
    if (reuseFree) {
        slotIndex = m_freeHead;
        m_freeHead = m_inhibitSlots[slotIndex].nextFree;
    } else {
        slotIndex = static_cast<uint32_t>(m_inhibitSlots.size());
        m_inhibitSlots.emplace_back();
    }

    const int32_t cookie = m_nextCookie;
    if (m_nextCookie == std::numeric_limits<int32_t>::max()) {
        m_nextCookie = 0;
    } else {
        ++m_nextCookie;
    }

    InhibitSlot& slot = m_inhibitSlots[slotIndex];
    const uint32_t gen = nextNonZeroGeneration32(slot.generation);
    slot.nextFree = kInvalidSlot;
    slot.densePos = static_cast<uint32_t>(m_activeCookies.size());
    slot.alive = 1;

    const bool wasInhibited = (m_hot.activeInhibitionCount > 0);
    m_activeCookies.push_back(cookie);
    m_activeSlotIndices.push_back(slotIndex);
    m_hot.activeInhibitionCount = static_cast<uint32_t>(m_activeCookies.size());

    result.handle = IdleInhibitHandle{slotIndex, gen};
    result.cookie = cookie;
    result.accepted = true;
    result.inhibitedChanged = !wasInhibited;
    result.inhibited = true;
    return result;
}

IdleInhibitResult IdleStore::releaseSlot(uint32_t slotIndex) noexcept
{
    IdleInhibitResult result;
    InhibitSlot& slot = m_inhibitSlots[slotIndex];
    const uint32_t densePos = slot.densePos;
    const uint32_t lastPos = static_cast<uint32_t>(m_activeCookies.size() - 1);

    if (densePos != lastPos) {
        const uint32_t movedSlotIndex = m_activeSlotIndices[lastPos];
        m_activeCookies[densePos] = m_activeCookies[lastPos];
        m_activeSlotIndices[densePos] = movedSlotIndex;
        m_inhibitSlots[movedSlotIndex].densePos = densePos;
    }
    m_activeCookies.pop_back();
    m_activeSlotIndices.pop_back();

    slot.alive = 0;
    slot.densePos = 0;
    slot.nextFree = m_freeHead;
    m_freeHead = slotIndex;

    m_hot.activeInhibitionCount = static_cast<uint32_t>(m_activeCookies.size());

    result.accepted = true;
    result.inhibited = (m_hot.activeInhibitionCount > 0);
    result.inhibitedChanged = !result.inhibited;
    return result;
}

IdleInhibitResult IdleStore::release(IdleInhibitHandle handle) noexcept
{
    if (!isInhibitionAlive(handle)) {
        IdleInhibitResult result;
        result.inhibited = isInhibited();
        return result;
    }
    return releaseSlot(handle.index);
}

IdleInhibitResult IdleStore::releaseCookie(int32_t cookie) noexcept
{
    if (cookie <= 0) {
        IdleInhibitResult result;
        result.inhibited = isInhibited();
        return result;
    }
    for (size_t i = 0; i < m_activeCookies.size(); ++i) {
        if (m_activeCookies[i] == cookie) {
            return releaseSlot(m_activeSlotIndices[i]);
        }
    }
    IdleInhibitResult result;
    result.inhibited = isInhibited();
    return result;
}

} // namespace PhosphorServiceIdle
