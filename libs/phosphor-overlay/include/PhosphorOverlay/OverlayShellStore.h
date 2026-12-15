// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorOverlay/ShellState.h>
#include <PhosphorOverlay/phosphoroverlay_export.h>

#include <QString>
#include <QStringList>
#include <QStringView>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace PhosphorOverlay {

/// Generational handle identifying one screen entry in OverlayShellStore.
struct ShellHandle
{
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return generation != 0;
    }

    [[nodiscard]] constexpr bool operator==(const ShellHandle&) const noexcept = default;
};

/// Hot per-screen overlay state flags stored in a dense contiguous array.
struct ShellHot
{
    static constexpr uint8_t FlagLive = 1u << 0;
    static constexpr uint8_t FlagAwaitingFirstFrame = 1u << 1;
    static constexpr uint8_t FlagKeyboardGrabDeferred = 1u << 2;
    static constexpr uint8_t FlagDestroying = 1u << 3;

    uint8_t flags = 0;
};
static_assert(sizeof(ShellHot) == 1);

/**
 * @brief QObject-free generational slot-map store for per-screen overlay shells.
 *
 * Replaces raw owning QHash<QString, ShellState*> and QSet<QString> tables with
 * dense parallel arrays and single-owner std::unique_ptr<ShellState> storage.
 * ShellState pointers remain stable across inserts, swap-and-pop removals of
 * other screens, and rekey() moves. Screen and failure snapshots are stored
 * directly in QStringLists so steady-state screenIds() and failureScreenIds()
 * queries allocate zero memory via implicit sharing.
 */
class PHOSPHOROVERLAY_EXPORT OverlayShellStore
{
public:
    OverlayShellStore() = default;
    OverlayShellStore(const OverlayShellStore&) = delete;
    OverlayShellStore& operator=(const OverlayShellStore&) = delete;
    OverlayShellStore(OverlayShellStore&& other) noexcept;
    OverlayShellStore& operator=(OverlayShellStore&& other) noexcept;
    ~OverlayShellStore() = default;

    [[nodiscard]] uint32_t count() const noexcept
    {
        return static_cast<uint32_t>(m_screenIds.size());
    }

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return m_screenIds.isEmpty();
    }

    [[nodiscard]] uint32_t failureCount() const noexcept
    {
        return static_cast<uint32_t>(m_failedScreenIds.size());
    }

    [[nodiscard]] std::span<const ShellHot> hotStates() const noexcept
    {
        return m_hot;
    }

    /// Snapshot of every screen id with a ShellState entry (zero-alloc COW copy).
    [[nodiscard]] QStringList screenIds() const noexcept
    {
        return m_screenIds;
    }

    /// Snapshot of every screen id currently marked failed (zero-alloc COW copy).
    [[nodiscard]] QStringList failureScreenIds() const noexcept
    {
        return m_failedScreenIds;
    }

    /// Look up the handle for @p screenId, or an invalid handle if absent.
    [[nodiscard]] ShellHandle handleFor(QStringView screenId) const noexcept;

    [[nodiscard]] bool isValid(ShellHandle handle) const noexcept;
    [[nodiscard]] bool hasState(QStringView screenId) const noexcept;

    [[nodiscard]] ShellState* stateFor(ShellHandle handle) noexcept;
    [[nodiscard]] const ShellState* stateFor(ShellHandle handle) const noexcept;
    [[nodiscard]] ShellState* stateFor(QStringView screenId) noexcept;
    [[nodiscard]] const ShellState* stateFor(QStringView screenId) const noexcept;

    /// Materialize an entry for @p screenId if absent and return its handle.
    [[nodiscard]] ShellHandle getOrCreateHandle(const QString& screenId);

    /// Read or mutate hot flags for a live handle.
    [[nodiscard]] uint8_t flags(ShellHandle handle) const noexcept;
    void setFlag(ShellHandle handle, uint8_t flag, bool on) noexcept;
    [[nodiscard]] bool testFlag(ShellHandle handle, uint8_t flag) const noexcept;

    /// Rekey a live entry from @p oldKey to @p newKey, keeping the same handle
    /// and ShellState address. Drops a stale non-live entry at @p newKey and
    /// clears @p newKey's failure flag on success.
    [[nodiscard]] bool rekey(QStringView oldKey, const QString& newKey);

    /// Remove an entry by handle or screen id, destroying its ShellState via RAII.
    bool remove(ShellHandle handle);
    bool remove(QStringView screenId);

    /// Sticky per-screen creation-failure flags.
    void markFailure(const QString& screenId);
    void clearFailure(QStringView screenId);
    [[nodiscard]] bool hasFailure(QStringView screenId) const noexcept;

    /// Remove all entries and failure flags.
    void clear() noexcept;

private:
    static constexpr uint32_t kInvalidSlot = 0xFFFFFFFFu;

    struct Slot
    {
        uint32_t generation = 0;
        uint32_t nextFree = kInvalidSlot;
        uint32_t densePos = 0;
        uint8_t alive = 0;
        uint8_t reserved[3] = {0, 0, 0};
    };
    static_assert(sizeof(Slot) == 16);

    static uint32_t nextNonZeroGeneration(uint32_t& counter) noexcept;
    [[nodiscard]] qsizetype findDenseIndex(QStringView screenId) const noexcept;
    [[nodiscard]] qsizetype findFailureIndex(QStringView screenId) const noexcept;
    bool removeDenseAt(qsizetype denseIdx);

    std::vector<Slot> m_slots;
    uint32_t m_freeHead = kInvalidSlot;

    // Dense parallel arrays indexed by densePos (0 .. count() - 1).
    QStringList m_screenIds;
    std::vector<uint32_t> m_slotIndices;
    std::vector<ShellHot> m_hot;
    std::vector<std::unique_ptr<ShellState>> m_states;

    // Dense contiguous list of screens currently marked creation-failed.
    QStringList m_failedScreenIds;
};

} // namespace PhosphorOverlay
