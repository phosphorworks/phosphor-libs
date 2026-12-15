// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QHashFunctions>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QVector>
#include <QtTypes>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>

namespace PhosphorCompositor {

/**
 * @brief Strongly typed 64-bit value handle for a compositor window.
 *
 * Replaces raw `void*` handles with an opaque, generational value type that
 * hosts can pack from a (slot index, generation) pair or a monotonic token.
 * Zero (`0`) is the invalid sentinel. No shared state keys on host pointers.
 */
struct WindowId
{
    std::uint64_t value = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return value != 0;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept
    {
        return isValid();
    }

    /**
     * @brief Pack a 32-bit slot index and 32-bit generation into a WindowId.
     *
     * Slot-map hosts must start generations at 1 (`generation >= 1`) so slot 0
     * never produces the invalid sentinel `0`.
     */
    [[nodiscard]] static constexpr WindowId pack(std::uint32_t slotIndex, std::uint32_t generation) noexcept
    {
        return WindowId{(static_cast<std::uint64_t>(generation) << 32) | static_cast<std::uint64_t>(slotIndex)};
    }

    [[nodiscard]] constexpr std::uint32_t slotIndex() const noexcept
    {
        return static_cast<std::uint32_t>(value & 0xFFFFFFFFu);
    }

    [[nodiscard]] constexpr std::uint32_t generation() const noexcept
    {
        return static_cast<std::uint32_t>(value >> 32);
    }

    constexpr auto operator<=>(const WindowId&) const noexcept = default;
};

/**
 * @brief Strongly typed 64-bit value handle for a compositor output.
 *
 * Zero (`0`) is the invalid sentinel. Supports the same 32+32 slot/generation
 * packing as WindowId for slot-map-backed compositors.
 */
struct OutputId
{
    std::uint64_t value = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return value != 0;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept
    {
        return isValid();
    }

    /**
     * @brief Pack a 32-bit slot index and 32-bit generation into an OutputId.
     *
     * Slot-map hosts must start generations at 1 (`generation >= 1`) so slot 0
     * never produces the invalid sentinel `0`.
     */
    [[nodiscard]] static constexpr OutputId pack(std::uint32_t slotIndex, std::uint32_t generation) noexcept
    {
        return OutputId{(static_cast<std::uint64_t>(generation) << 32) | static_cast<std::uint64_t>(slotIndex)};
    }

    [[nodiscard]] constexpr std::uint32_t slotIndex() const noexcept
    {
        return static_cast<std::uint32_t>(value & 0xFFFFFFFFu);
    }

    [[nodiscard]] constexpr std::uint32_t generation() const noexcept
    {
        return static_cast<std::uint32_t>(value >> 32);
    }

    constexpr auto operator<=>(const OutputId&) const noexcept = default;
};

/**
 * @brief Opaque token identifying a single-shot per-output host timer.
 *
 * Zero (`0`) is the invalid sentinel.
 */
struct TimerToken
{
    std::uint64_t value = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return value != 0;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept
    {
        return isValid();
    }

    constexpr auto operator<=>(const TimerToken&) const noexcept = default;
};

[[nodiscard]] inline std::size_t qHash(WindowId id, std::size_t seed = 0) noexcept
{
    return ::qHash(id.value, seed);
}

[[nodiscard]] inline std::size_t qHash(OutputId id, std::size_t seed = 0) noexcept
{
    return ::qHash(id.value, seed);
}

[[nodiscard]] inline std::size_t qHash(TimerToken token, std::size_t seed = 0) noexcept
{
    return ::qHash(token.value, seed);
}

/// Wire protocol spoken by a managed client surface.
enum class ClientProtocol : std::uint8_t {
    Unknown = 0,
    Wayland = 1,
    X11 = 2,
};

/// Opt-in trait enabling uniform bitwise operators on scoped flag enums.
template<typename E>
struct EnableBitmaskOperators : std::false_type
{
};

template<typename E>
concept BitmaskEnum = std::is_enum_v<E> && EnableBitmaskOperators<E>::value;

template<BitmaskEnum E>
[[nodiscard]] constexpr E operator|(E a, E b) noexcept
{
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(static_cast<U>(a) | static_cast<U>(b)));
}

template<BitmaskEnum E>
[[nodiscard]] constexpr E operator&(E a, E b) noexcept
{
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(static_cast<U>(a) & static_cast<U>(b)));
}

template<BitmaskEnum E>
[[nodiscard]] constexpr E operator^(E a, E b) noexcept
{
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(static_cast<U>(a) ^ static_cast<U>(b)));
}

template<BitmaskEnum E>
[[nodiscard]] constexpr E operator~(E a) noexcept
{
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(~static_cast<U>(a)));
}

template<BitmaskEnum E>
constexpr E& operator|=(E& a, E b) noexcept
{
    a = a | b;
    return a;
}

template<BitmaskEnum E>
constexpr E& operator&=(E& a, E b) noexcept
{
    a = a & b;
    return a;
}

template<BitmaskEnum E>
constexpr E& operator^=(E& a, E b) noexcept
{
    a = a ^ b;
    return a;
}

/// Structural role and window type flags reported by the host.
enum class WindowRoleFlags : std::uint16_t {
    None = 0,
    Normal = 1u << 0,
    Dialog = 1u << 1,
    Utility = 1u << 2,
    Splash = 1u << 3,
    Dock = 1u << 4,
    Desktop = 1u << 5,
    Popup = 1u << 6,
    Transient = 1u << 7,
    Modal = 1u << 8,
    Special = 1u << 9,
};

template<>
struct EnableBitmaskOperators<WindowRoleFlags> : std::true_type
{
};

/// Returns true when @p test is non-empty and every bit of @p test is set in @p flags.
[[nodiscard]] constexpr bool hasRole(WindowRoleFlags flags, WindowRoleFlags test) noexcept
{
    return test != WindowRoleFlags::None && (flags & test) == test;
}

/// Packed runtime state bits for a window snapshot.
enum class WindowStateFlags : std::uint32_t {
    None = 0,
    Minimized = 1u << 0,
    MaximizedHorizontal = 1u << 1,
    MaximizedVertical = 1u << 2,
    Maximized = MaximizedHorizontal | MaximizedVertical,
    RequestedMaximizedHorizontal = 1u << 3,
    RequestedMaximizedVertical = 1u << 4,
    RequestedMaximized = RequestedMaximizedHorizontal | RequestedMaximizedVertical,
    Fullscreen = 1u << 5,
    RequestedFullscreen = 1u << 6,
    KeepAbove = 1u << 7,
    KeepBelow = 1u << 8,
    InteractiveMove = 1u << 9,
    InteractiveResize = 1u << 10,
    HasServerDecoration = 1u << 11,
    NoBorder = 1u << 12,
    UserCanSetNoBorder = 1u << 13,
    OnAllDesktops = 1u << 14,
    OnAllActivities = 1u << 15,
    SkipTaskbar = 1u << 16,
    SkipPager = 1u << 17,
    SkipSwitcher = 1u << 18,
    Active = 1u << 19,
};

template<>
struct EnableBitmaskOperators<WindowStateFlags> : std::true_type
{
};

/// Returns true when @p test is non-empty and every bit of @p test is set in @p flags.
[[nodiscard]] constexpr bool hasState(WindowStateFlags flags, WindowStateFlags test) noexcept
{
    return test != WindowStateFlags::None && (flags & test) == test;
}

/// Returns true when at least one bit of @p mask is set in @p flags.
[[nodiscard]] constexpr bool hasAnyState(WindowStateFlags flags, WindowStateFlags mask) noexcept
{
    return (flags & mask) != WindowStateFlags::None;
}

/// Flags controlling how IHost::applyGeometry applies a target rectangle.
enum class GeometryApplyFlags : std::uint8_t {
    None = 0,
    SkipAnimation = 1u << 0,
    Interactive = 1u << 1,
    /// Re-assert the frame rectangle directly without placement side effects
    /// (animations, command stamps, placement locks, or drag deferral).
    Raw = 1u << 2,
};

template<>
struct EnableBitmaskOperators<GeometryApplyFlags> : std::true_type
{
};

/// Returns true when @p test is non-empty and every bit of @p test is set in @p flags.
[[nodiscard]] constexpr bool hasFlag(GeometryApplyFlags flags, GeometryApplyFlags test) noexcept
{
    return test != GeometryApplyFlags::None && (flags & test) == test;
}

/// Edge bitmask for interactive resize start events.
enum class MoveResizeEdge : std::uint8_t {
    None = 0,
    Left = 1u << 0,
    Right = 1u << 1,
    Top = 1u << 2,
    Bottom = 1u << 3,
};

template<>
struct EnableBitmaskOperators<MoveResizeEdge> : std::true_type
{
};

/// Returns true when @p test is non-empty and every bit of @p test is set in @p flags.
[[nodiscard]] constexpr bool hasEdge(MoveResizeEdge flags, MoveResizeEdge test) noexcept
{
    return test != MoveResizeEdge::None && (flags & test) == test;
}

/// Returns true when at least one bit of @p mask is set in @p flags.
[[nodiscard]] constexpr bool hasAnyEdge(MoveResizeEdge flags, MoveResizeEdge mask) noexcept
{
    return (flags & mask) != MoveResizeEdge::None;
}

/// Bitmask of window properties that changed in an IHostObserver::onWindowChanged event.
enum class WindowChangeFlags : std::uint16_t {
    None = 0,
    Geometry = 1u << 0,
    Output = 1u << 1,
    Desktop = 1u << 2,
    Activity = 1u << 3,
    Minimized = 1u << 4,
    Maximized = 1u << 5,
    Fullscreen = 1u << 6,
    KeepAbove = 1u << 7,
    KeepBelow = 1u << 8,
    NoBorder = 1u << 9,
    Caption = 1u << 10,
    Active = 1u << 11,
    Stacking = 1u << 12,
};

template<>
struct EnableBitmaskOperators<WindowChangeFlags> : std::true_type
{
};

/// Returns true when @p test is non-empty and every bit of @p test is set in @p flags.
[[nodiscard]] constexpr bool hasChange(WindowChangeFlags flags, WindowChangeFlags test) noexcept
{
    return test != WindowChangeFlags::None && (flags & test) == test;
}

/// Returns true when at least one bit of @p mask is set in @p flags.
[[nodiscard]] constexpr bool hasAnyChange(WindowChangeFlags flags, WindowChangeFlags mask) noexcept
{
    return (flags & mask) != WindowChangeFlags::None;
}

/**
 * @brief Flat value snapshot of all host-known facts for one window.
 *
 * Hot numeric and geometric fields come first, followed by cold string and
 * list fields. Filled in one call by IHost::windowSnapshot() or
 * IHost::fillWindowSnapshots() so shared placement handlers inspect a
 * contiguous value struct instead of issuing per-property virtual calls.
 */
struct WindowSnapshot
{
    WindowId id;
    OutputId outputId;
    QRectF frameGeometry;
    QRectF pendingGeometry;
    QSizeF minSize;
    QSizeF maxSize;
    qint64 pid = 0;
    WindowStateFlags state = WindowStateFlags::None;
    WindowRoleFlags role = WindowRoleFlags::None;
    ClientProtocol protocol = ClientProtocol::Unknown;

    QString stableId;
    QString appId;
    QString windowClass;
    QString caption;
    QString screenId;
    QVector<QString> desktops;
    QVector<QString> activities;

    [[nodiscard]] bool isValid() const noexcept
    {
        return id.isValid();
    }
};

/**
 * @brief Flat value snapshot of one compositor output.
 *
 * Hot geometric and timing POD fields come first, followed by cold string
 * identifiers.
 */
struct OutputSnapshot
{
    OutputId id;
    QRectF geometry;
    QRectF workArea;
    qreal scale = 1.0;
    QSize pixelSize;
    /// Refresh rate in millihertz (for example 60000 for 60 Hz).
    int refreshRateMilliHz = 60000;

    QString screenId;
    QString name;

    [[nodiscard]] bool isValid() const noexcept
    {
        return id.isValid();
    }
};

} // namespace PhosphorCompositor

template<>
struct std::hash<PhosphorCompositor::WindowId>
{
    [[nodiscard]] std::size_t operator()(PhosphorCompositor::WindowId id) const noexcept
    {
        return std::hash<std::uint64_t>{}(id.value);
    }
};

template<>
struct std::hash<PhosphorCompositor::OutputId>
{
    [[nodiscard]] std::size_t operator()(PhosphorCompositor::OutputId id) const noexcept
    {
        return std::hash<std::uint64_t>{}(id.value);
    }
};

template<>
struct std::hash<PhosphorCompositor::TimerToken>
{
    [[nodiscard]] std::size_t operator()(PhosphorCompositor::TimerToken token) const noexcept
    {
        return std::hash<std::uint64_t>{}(token.value);
    }
};
