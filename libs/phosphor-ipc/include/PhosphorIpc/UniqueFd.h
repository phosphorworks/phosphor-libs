// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <utility>

#include <unistd.h>

namespace PhosphorIpc {

// Owns one file descriptor, and closes it at its end.
class UniqueFd
{
public:
    UniqueFd() = default;
    explicit UniqueFd(int descriptor)
        : m_descriptor(descriptor)
    {
    }
    UniqueFd(UniqueFd&& other) noexcept
        : m_descriptor(other.release())
    {
    }
    UniqueFd& operator=(UniqueFd&& other) noexcept
    {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    ~UniqueFd()
    {
        reset();
    }

    [[nodiscard]] bool isValid() const
    {
        return m_descriptor >= 0;
    }
    // -1 without one.
    [[nodiscard]] int get() const
    {
        return m_descriptor;
    }
    // The caller owns the descriptor from now on.
    [[nodiscard]] int release()
    {
        return std::exchange(m_descriptor, -1);
    }
    void reset(int descriptor = -1)
    {
        const int old = std::exchange(m_descriptor, descriptor);
        if (old >= 0) {
            ::close(old);
        }
    }

private:
    int m_descriptor = -1;
};

} // namespace PhosphorIpc
