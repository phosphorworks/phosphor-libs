// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorOverlay/OverlayShellStore.h>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace PhosphorOverlay {

OverlayShellStore::OverlayShellStore(OverlayShellStore&& other) noexcept
    : m_slots(std::move(other.m_slots))
    , m_freeHead(std::exchange(other.m_freeHead, kInvalidSlot))
    , m_screenIds(std::move(other.m_screenIds))
    , m_slotIndices(std::move(other.m_slotIndices))
    , m_hot(std::move(other.m_hot))
    , m_states(std::move(other.m_states))
    , m_failedScreenIds(std::move(other.m_failedScreenIds))
{
    other.clear();
}

OverlayShellStore& OverlayShellStore::operator=(OverlayShellStore&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    m_slots = std::move(other.m_slots);
    m_freeHead = std::exchange(other.m_freeHead, kInvalidSlot);
    m_screenIds = std::move(other.m_screenIds);
    m_slotIndices = std::move(other.m_slotIndices);
    m_hot = std::move(other.m_hot);
    m_states = std::move(other.m_states);
    m_failedScreenIds = std::move(other.m_failedScreenIds);
    other.clear();
    return *this;
}

uint32_t OverlayShellStore::nextNonZeroGeneration(uint32_t& counter) noexcept
{
    ++counter;
    if (counter == 0) {
        ++counter;
    }
    return counter;
}

qsizetype OverlayShellStore::findDenseIndex(QStringView screenId) const noexcept
{
    const qsizetype n = m_screenIds.size();
    const QString* data = m_screenIds.constData();
    for (qsizetype i = 0; i < n; ++i) {
        if (QStringView(data[i]) == screenId) {
            return i;
        }
    }
    return -1;
}

qsizetype OverlayShellStore::findFailureIndex(QStringView screenId) const noexcept
{
    const qsizetype n = m_failedScreenIds.size();
    const QString* data = m_failedScreenIds.constData();
    for (qsizetype i = 0; i < n; ++i) {
        if (QStringView(data[i]) == screenId) {
            return i;
        }
    }
    return -1;
}

ShellHandle OverlayShellStore::handleFor(QStringView screenId) const noexcept
{
    const qsizetype denseIdx = findDenseIndex(screenId);
    if (denseIdx < 0) {
        return {};
    }
    const uint32_t slotIdx = m_slotIndices[static_cast<std::size_t>(denseIdx)];
    return ShellHandle{slotIdx, m_slots[slotIdx].generation};
}

bool OverlayShellStore::isValid(ShellHandle handle) const noexcept
{
    if (!handle.isValid() || handle.index >= m_slots.size()) {
        return false;
    }
    const Slot& slot = m_slots[handle.index];
    return slot.alive != 0 && slot.generation == handle.generation;
}

bool OverlayShellStore::hasState(QStringView screenId) const noexcept
{
    return findDenseIndex(screenId) >= 0;
}

ShellState* OverlayShellStore::stateFor(ShellHandle handle) noexcept
{
    if (!isValid(handle)) {
        return nullptr;
    }
    return m_states[m_slots[handle.index].densePos].get();
}

const ShellState* OverlayShellStore::stateFor(ShellHandle handle) const noexcept
{
    if (!isValid(handle)) {
        return nullptr;
    }
    return m_states[m_slots[handle.index].densePos].get();
}

ShellState* OverlayShellStore::stateFor(QStringView screenId) noexcept
{
    const qsizetype denseIdx = findDenseIndex(screenId);
    return denseIdx < 0 ? nullptr : m_states[static_cast<std::size_t>(denseIdx)].get();
}

const ShellState* OverlayShellStore::stateFor(QStringView screenId) const noexcept
{
    const qsizetype denseIdx = findDenseIndex(screenId);
    return denseIdx < 0 ? nullptr : m_states[static_cast<std::size_t>(denseIdx)].get();
}

ShellHandle OverlayShellStore::getOrCreateHandle(const QString& screenId)
{
    if (const ShellHandle existing = handleFor(screenId); existing.isValid()) {
        return existing;
    }

    const bool reuseFree = (m_freeHead != kInvalidSlot);
    if (!reuseFree && m_slots.size() >= kInvalidSlot) {
        return {};
    }

    // Allocate the ShellState and grow parallel storage geometrically before
    // mutating slot or free-list state so invariants hold on allocation paths.
    auto state = std::make_unique<ShellState>();
    const std::size_t nextDense = m_states.size() + 1;
    auto growCapacity = [](std::size_t currentCap, std::size_t needed) noexcept -> std::size_t {
        const std::size_t doubled = currentCap <= (kInvalidSlot / 2) ? (currentCap * 2) : kInvalidSlot;
        return std::max<std::size_t>(needed, std::max<std::size_t>(4, doubled));
    };
    if (!reuseFree && m_slots.capacity() < m_slots.size() + 1) {
        m_slots.reserve(growCapacity(m_slots.capacity(), m_slots.size() + 1));
    }
    if (m_slotIndices.capacity() < nextDense) {
        m_slotIndices.reserve(growCapacity(m_slotIndices.capacity(), nextDense));
    }
    if (m_hot.capacity() < nextDense) {
        m_hot.reserve(growCapacity(m_hot.capacity(), nextDense));
    }
    if (m_states.capacity() < nextDense) {
        m_states.reserve(growCapacity(m_states.capacity(), nextDense));
    }
    if (static_cast<std::size_t>(m_screenIds.capacity()) < nextDense) {
        m_screenIds.reserve(
            static_cast<qsizetype>(growCapacity(static_cast<std::size_t>(m_screenIds.capacity()), nextDense)));
    }

    uint32_t slotIdx = kInvalidSlot;
    if (reuseFree) {
        slotIdx = m_freeHead;
        m_freeHead = m_slots[slotIdx].nextFree;
    } else {
        slotIdx = static_cast<uint32_t>(m_slots.size());
        m_slots.emplace_back();
    }

    Slot& slot = m_slots[slotIdx];
    const uint32_t gen = nextNonZeroGeneration(slot.generation);
    slot.nextFree = kInvalidSlot;
    slot.densePos = static_cast<uint32_t>(m_states.size());
    slot.alive = 1;

    m_screenIds.push_back(screenId);
    m_slotIndices.push_back(slotIdx);
    m_hot.push_back(ShellHot{});
    m_states.push_back(std::move(state));

    return ShellHandle{slotIdx, gen};
}

uint8_t OverlayShellStore::flags(ShellHandle handle) const noexcept
{
    if (!isValid(handle)) {
        return 0;
    }
    return m_hot[m_slots[handle.index].densePos].flags;
}

void OverlayShellStore::setFlag(ShellHandle handle, uint8_t flag, bool on) noexcept
{
    if (!isValid(handle)) {
        return;
    }
    uint8_t& bits = m_hot[m_slots[handle.index].densePos].flags;
    if (on) {
        bits |= flag;
    } else {
        bits &= static_cast<uint8_t>(~flag);
    }
}

bool OverlayShellStore::testFlag(ShellHandle handle, uint8_t flag) const noexcept
{
    return (flags(handle) & flag) != 0;
}

bool OverlayShellStore::rekey(QStringView oldKey, const QString& newKey)
{
    const qsizetype donorDense = findDenseIndex(oldKey);
    if (donorDense < 0) {
        return false;
    }
    const auto donorPos = static_cast<std::size_t>(donorDense);
    if ((m_hot[donorPos].flags & (ShellHot::FlagLive | ShellHot::FlagDestroying)) != ShellHot::FlagLive) {
        return false;
    }
    if (oldKey == QStringView(newKey)) {
        return true;
    }

    const uint32_t donorSlotIdx = m_slotIndices[donorPos];
    const QString newKeyCopy = newKey;
    const qsizetype existingDense = findDenseIndex(newKeyCopy);
    if (existingDense >= 0) {
        const auto existingPos = static_cast<std::size_t>(existingDense);
        if ((m_hot[existingPos].flags & (ShellHot::FlagLive | ShellHot::FlagDestroying)) != 0) {
            return false;
        }
        // Drop the stale non-live entry at newKey. Removing may swap donor into
        // existingPos, so re-read donor's densePos from donorSlotIdx afterward.
        removeDenseAt(existingDense);
    }

    const uint32_t updatedDonorPos = m_slots[donorSlotIdx].densePos;
    m_screenIds[static_cast<qsizetype>(updatedDonorPos)] = newKeyCopy;
    clearFailure(newKeyCopy);
    return true;
}

bool OverlayShellStore::removeDenseAt(qsizetype denseIdx)
{
    if (denseIdx < 0 || denseIdx >= m_screenIds.size()) {
        return false;
    }
    const auto pos = static_cast<std::size_t>(denseIdx);
    const std::size_t lastPos = m_states.size() - 1;
    const uint32_t slotIdx = m_slotIndices[pos];

    std::unique_ptr<ShellState> removedState = std::move(m_states[pos]);
    if (pos != lastPos) {
        const uint32_t movedSlotIdx = m_slotIndices[lastPos];
        m_screenIds[denseIdx] = std::move(m_screenIds[static_cast<qsizetype>(lastPos)]);
        m_slotIndices[pos] = movedSlotIdx;
        m_hot[pos] = m_hot[lastPos];
        m_states[pos] = std::move(m_states[lastPos]);
        m_slots[movedSlotIdx].densePos = static_cast<uint32_t>(pos);
    }
    m_screenIds.pop_back();
    m_slotIndices.pop_back();
    m_hot.pop_back();
    m_states.pop_back();

    Slot& slot = m_slots[slotIdx];
    slot.alive = 0;
    slot.densePos = 0;
    slot.nextFree = m_freeHead;
    m_freeHead = slotIdx;
    return true;
}

bool OverlayShellStore::remove(ShellHandle handle)
{
    if (!isValid(handle)) {
        return false;
    }
    return removeDenseAt(static_cast<qsizetype>(m_slots[handle.index].densePos));
}

bool OverlayShellStore::remove(QStringView screenId)
{
    return removeDenseAt(findDenseIndex(screenId));
}

void OverlayShellStore::markFailure(const QString& screenId)
{
    if (findFailureIndex(screenId) >= 0) {
        return;
    }
    m_failedScreenIds.push_back(screenId);
}

void OverlayShellStore::clearFailure(QStringView screenId)
{
    const qsizetype idx = findFailureIndex(screenId);
    if (idx < 0) {
        return;
    }
    const qsizetype last = m_failedScreenIds.size() - 1;
    if (idx != last) {
        m_failedScreenIds[idx] = std::move(m_failedScreenIds[last]);
    }
    m_failedScreenIds.pop_back();
}

bool OverlayShellStore::hasFailure(QStringView screenId) const noexcept
{
    return findFailureIndex(screenId) >= 0;
}

void OverlayShellStore::clear() noexcept
{
    m_states.clear();
    m_hot.clear();
    m_slotIndices.clear();
    m_screenIds.clear();
    m_failedScreenIds.clear();
    m_slots.clear();
    m_freeHead = kInvalidSlot;
}

} // namespace PhosphorOverlay
