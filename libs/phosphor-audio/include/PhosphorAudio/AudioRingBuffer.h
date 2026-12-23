// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace PhosphorAudio {

/**
 * @brief Lock-free single-producer single-consumer (SPSC) ring buffer for
 *        interleaved stereo float PCM frames.
 *
 * One frame holds two contiguous float samples (left, right). Capacity is
 * rounded up to a power of two at construction time so all runtime indexing
 * uses bitmasks with zero heap allocations and zero locks.
 *
 * Threading contract:
 * - At most one producer thread calls pushInterleavedStereo().
 * - At most one consumer thread calls popInterleavedStereo().
 * - clear() must be called only when producer and consumer are quiescent.
 */
class AudioRingBuffer
{
public:
    static constexpr std::size_t kDefaultCapacityFrames = 16384;
    static constexpr std::size_t kMinCapacityFrames = 2;
    static constexpr std::size_t kMaxCapacityFrames = std::size_t{1} << 24;
    static constexpr std::size_t kChannels = 2;

    explicit AudioRingBuffer(std::size_t capacityFrames = kDefaultCapacityFrames)
        : m_capacityFrames(normalizeCapacity(capacityFrames))
        , m_mask(m_capacityFrames - 1)
        , m_storage(m_capacityFrames * kChannels, 0.0f)
    {
    }

    ~AudioRingBuffer() = default;
    AudioRingBuffer(const AudioRingBuffer&) = delete;
    AudioRingBuffer& operator=(const AudioRingBuffer&) = delete;
    AudioRingBuffer(AudioRingBuffer&&) = delete;
    AudioRingBuffer& operator=(AudioRingBuffer&&) = delete;

    /// Push interleaved stereo float samples from the producer thread.
    /// RT-safe, wait-free, and allocation-free. Any trailing odd float is
    /// ignored. When the buffer cannot fit all input frames, writes as many
    /// leading frames as fit and records the dropped frame count.
    /// Returns the number of stereo frames written.
    std::size_t pushInterleavedStereo(std::span<const float> samples) noexcept
    {
        const std::size_t inputFrames = samples.size() / kChannels;
        if (inputFrames == 0) {
            return 0;
        }

        const std::uint64_t write = m_writeFrame.load(std::memory_order_relaxed);
        const std::uint64_t read = m_readFrame.load(std::memory_order_acquire);
        const std::size_t used = static_cast<std::size_t>(write - read);
        const std::size_t freeFrames = (used < m_capacityFrames) ? (m_capacityFrames - used) : 0;
        const std::size_t toWrite = std::min(inputFrames, freeFrames);

        if (inputFrames > toWrite) {
            m_droppedFrames.fetch_add(static_cast<std::uint64_t>(inputFrames - toWrite), std::memory_order_relaxed);
        }

        if (toWrite == 0) {
            return 0;
        }

        const std::size_t startIdx = static_cast<std::size_t>(write & m_mask);
        const std::size_t firstPart = std::min(toWrite, m_capacityFrames - startIdx);
        std::memcpy(m_storage.data() + startIdx * kChannels, samples.data(), firstPart * kChannels * sizeof(float));

        const std::size_t secondPart = toWrite - firstPart;
        if (secondPart > 0) {
            std::memcpy(m_storage.data(), samples.data() + firstPart * kChannels,
                        secondPart * kChannels * sizeof(float));
        }

        m_writeFrame.store(write + static_cast<std::uint64_t>(toWrite), std::memory_order_release);
        return toWrite;
    }

    /// Pop interleaved stereo float samples from the consumer thread into @p dst.
    /// Wait-free and allocation-free. Reads at most dst.size() / 2 frames.
    /// Returns the number of stereo frames read.
    std::size_t popInterleavedStereo(std::span<float> dst) noexcept
    {
        const std::size_t maxFrames = dst.size() / kChannels;
        if (maxFrames == 0) {
            return 0;
        }

        const std::uint64_t read = m_readFrame.load(std::memory_order_relaxed);
        const std::uint64_t write = m_writeFrame.load(std::memory_order_acquire);
        const std::size_t available = static_cast<std::size_t>(write - read);
        const std::size_t toRead = std::min(maxFrames, available);

        if (toRead == 0) {
            return 0;
        }

        const std::size_t startIdx = static_cast<std::size_t>(read & m_mask);
        const std::size_t firstPart = std::min(toRead, m_capacityFrames - startIdx);
        std::memcpy(dst.data(), m_storage.data() + startIdx * kChannels, firstPart * kChannels * sizeof(float));

        const std::size_t secondPart = toRead - firstPart;
        if (secondPart > 0) {
            std::memcpy(dst.data() + firstPart * kChannels, m_storage.data(), secondPart * kChannels * sizeof(float));
        }

        m_readFrame.store(read + static_cast<std::uint64_t>(toRead), std::memory_order_release);
        return toRead;
    }

    /// Approximate number of stereo frames currently available to read.
    [[nodiscard]] std::size_t availableFrames() const noexcept
    {
        const std::uint64_t write = m_writeFrame.load(std::memory_order_acquire);
        const std::uint64_t read = m_readFrame.load(std::memory_order_acquire);
        const std::size_t diff = static_cast<std::size_t>(write - read);
        return (diff <= m_capacityFrames) ? diff : 0;
    }

    /// Fixed capacity in stereo frames (always a power of two).
    [[nodiscard]] std::size_t capacityFrames() const noexcept
    {
        return m_capacityFrames;
    }

    /// Cumulative number of stereo frames dropped on producer overflow.
    [[nodiscard]] std::uint64_t droppedFrames() const noexcept
    {
        return m_droppedFrames.load(std::memory_order_relaxed);
    }

    /// Reset buffer indices and drop counter. Call only while stopped.
    void clear() noexcept
    {
        m_writeFrame.store(0, std::memory_order_relaxed);
        m_readFrame.store(0, std::memory_order_relaxed);
        m_droppedFrames.store(0, std::memory_order_relaxed);
    }

private:
    static constexpr std::size_t normalizeCapacity(std::size_t requested) noexcept
    {
        if (requested <= kMinCapacityFrames) {
            return kMinCapacityFrames;
        }
        if (requested >= kMaxCapacityFrames) {
            return kMaxCapacityFrames;
        }
        return std::bit_ceil(requested);
    }

    std::size_t m_capacityFrames;
    std::size_t m_mask;
    std::vector<float> m_storage;

    alignas(64) std::atomic<std::uint64_t> m_writeFrame{0};
    alignas(64) std::atomic<std::uint64_t> m_readFrame{0};
    alignas(64) std::atomic<std::uint64_t> m_droppedFrames{0};
};

} // namespace PhosphorAudio
