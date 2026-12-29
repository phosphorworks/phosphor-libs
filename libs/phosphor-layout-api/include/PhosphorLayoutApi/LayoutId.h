// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorLayoutApi/ModeId.h>

#include <QLatin1Char>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QString>
#include <QStringView>
#include <QtGlobal>

#include <concepts>

namespace PhosphorLayout {

/// LayoutPreview::id namespace utilities.
///
/// Layout ids share one string namespace across placement modes:
///
/// - Manual snapping layouts use unprefixed UUID strings (or plain tokens such
///   as the reserved opt-out word).
/// - Prefixed modes use `"<modeId>:<payload>"` where `<modeId>` is a valid
///   @ref ModeId (`[a-z0-9][a-z0-9-]*`), for example `"autotile:<algorithmId>"`
///   or `"monocle:<presetId>"`. An empty payload (`"<modeId>:"`) is valid and
///   denotes "this mode, default payload".
/// - Scrolling's assignment id is the bare sentinel `"scrolling:"` (compared
///   exact by @ref isScrolling), while the rules-visible ActiveLayout stamp
///   uses `"scrolling:<templateUuid>"` (@ref isScrollingFamily).
///
/// All mode-prefix construction, parsing, and classification goes through the
/// generic helpers here. Legacy built-in helpers (`isAutotile`, `isScrolling`,
/// `extractAlgorithmId`, `makeAutotileId`, etc.) wrap the generic helpers.
namespace LayoutId {

inline constexpr QLatin1Char PrefixSeparator{':'};
inline constexpr QLatin1String AutotilePrefix{"autotile:"};
/// Scrolling has no layout entity, so its whole id is the bare sentinel —
/// it exists so a mode-only Scrolling assignment carries a NON-EMPTY
/// activeLayoutId() and survives the assignment cascade's non-empty-id
/// visitors (exactly like the bare "autotile:" shape the KCM writes).
inline constexpr QLatin1String ScrollingId{"scrolling:"};

/// True when @p modeId matches `[a-z0-9][a-z0-9-]*`.
inline constexpr bool isValidModeId(QStringView modeId) noexcept
{
    return ModeId::isValid(modeId);
}

inline bool isValidModeId(const QString& modeId) noexcept
{
    return ModeId::isValid(QStringView(modeId));
}

inline constexpr bool isValidModeId(QLatin1StringView modeId) noexcept
{
    return ModeId::isValid(modeId);
}

/// Zero-allocation view of the `<modeId>` prefix of `"<modeId>:<payload>"`.
/// Returns an empty view when @p id has no `:` separator or the leading
/// segment is not a valid @ref ModeId. The returned view borrows storage from
/// @p id and must not outlive it.
inline constexpr QStringView prefixOfView(QStringView id) noexcept
{
    const qsizetype sep = id.indexOf(u':');
    if (sep <= 0) {
        return {};
    }
    const QStringView candidate = id.first(sep);
    return ModeId::isValid(candidate) ? candidate : QStringView{};
}

/// Extract the `<modeId>` prefix from `"<modeId>:<payload>"`, or empty when
/// @p id carries no valid mode prefix.
inline QString prefixOf(QStringView id)
{
    return prefixOfView(id).toString();
}

inline QString prefixOf(const QString& id)
{
    return prefixOfView(QStringView(id)).toString();
}

/// True when @p id begins with a valid `"<modeId>:"` prefix.
inline constexpr bool hasModePrefix(QStringView id) noexcept
{
    return !prefixOfView(id).isEmpty();
}

inline bool hasModePrefix(const QString& id) noexcept
{
    return hasModePrefix(QStringView(id));
}

/// True when @p id begins with `"<modeId>:"` for the specific valid @p modeId.
inline constexpr bool hasModePrefix(QStringView id, QStringView modeId) noexcept
{
    if (!ModeId::isValid(modeId)) {
        return false;
    }
    return prefixOfView(id) == modeId;
}

inline bool hasModePrefix(const QString& id, QStringView modeId) noexcept
{
    return hasModePrefix(QStringView(id), modeId);
}

inline constexpr bool hasModePrefix(QStringView id, QLatin1StringView modeId) noexcept
{
    if (!ModeId::isValid(modeId)) {
        return false;
    }
    return prefixOfView(id) == modeId;
}

inline bool hasModePrefix(const QString& id, QLatin1StringView modeId) noexcept
{
    return hasModePrefix(QStringView(id), modeId);
}

/// Zero-allocation view of the payload portion of @p id.
/// For a prefixed `"<modeId>:<payload>"` id, returns the slice after the first
/// `:` (empty for `"<modeId>:"`). For an unprefixed id (such as a manual layout
/// UUID), returns @p id unchanged. The returned view borrows storage from @p id
/// and must not outlive it.
inline constexpr QStringView payloadOfView(QStringView id) noexcept
{
    const QStringView prefix = prefixOfView(id);
    if (prefix.isEmpty()) {
        return id;
    }
    const qsizetype payloadStart = prefix.size() + 1;
    if (id.size() <= payloadStart) {
        return {};
    }
    return id.sliced(payloadStart);
}

/// Extract the payload portion of @p id (after `<modeId>:` when prefixed, or
/// @p id itself when unprefixed).
inline QString payloadOf(QStringView id)
{
    return payloadOfView(id).toString();
}

inline QString payloadOf(const QString& id)
{
    return payloadOfView(QStringView(id)).toString();
}

namespace detail {

inline QString toQString(QStringView value)
{
    return value.toString();
}

inline QString toQString(QLatin1StringView value)
{
    return value.isEmpty() ? QString() : QString::fromLatin1(value.data(), value.size());
}

template<typename ModeStr, typename PayloadStr>
inline QString formatPrefixed(ModeStr modeId, PayloadStr payload)
{
    if (!ModeId::isValid(modeId)) {
        qWarning("PhosphorLayout::LayoutId::makePrefixed called with invalid modeId: %s",
                 qUtf8Printable(toQString(modeId)));
        return {};
    }
    QString out;
    out.reserve(modeId.size() + 1 + payload.size());
    out.append(modeId);
    out.append(PrefixSeparator);
    if (!payload.isEmpty()) {
        out.append(payload);
    }
    return out;
}

} // namespace detail

/// Build `"<modeId>:<payload>"` for a valid @p modeId.
/// An empty @p payload produces the bare `"<modeId>:"` prefix.
/// An invalid @p modeId logs a warning and returns an empty string.
inline QString makePrefixed(QStringView modeId, QStringView payload = {})
{
    return detail::formatPrefixed(modeId, payload);
}

inline QString makePrefixed(QLatin1StringView modeId, QStringView payload = {})
{
    return detail::formatPrefixed(modeId, payload);
}

template<std::same_as<QLatin1StringView> Payload>
inline QString makePrefixed(QLatin1StringView modeId, Payload payload)
{
    return detail::formatPrefixed(modeId, payload);
}

template<std::same_as<QLatin1StringView> Payload>
inline QString makePrefixed(QStringView modeId, Payload payload)
{
    return detail::formatPrefixed(modeId, payload);
}

/// Zero-allocation view of the ModeId associated with @p id.
/// Prefixed ids return their `<modeId>` prefix. Non-empty unprefixed ids
/// (UUIDs or plain snapping tokens) default to `"snapping"`. An empty id
/// returns an empty view.
inline constexpr QStringView modeIdForLayoutIdView(QStringView id) noexcept
{
    if (id.isEmpty()) {
        return {};
    }
    const QStringView prefix = prefixOfView(id);
    if (!prefix.isEmpty()) {
        return prefix;
    }
    return u"snapping";
}

/// Resolve the ModeId for @p id: explicit prefix when prefixed, `"snapping"`
/// for non-empty unprefixed ids, or empty for an empty id.
inline QString modeIdForLayoutId(QStringView id)
{
    return modeIdForLayoutIdView(id).toString();
}

inline QString modeIdForLayoutId(const QString& id)
{
    return modeIdForLayoutIdView(QStringView(id)).toString();
}

// ── Legacy built-in wrappers over the generic prefix helpers ────────────────

inline bool isAutotile(QStringView id) noexcept
{
    return hasModePrefix(id, ModeId::Autotile);
}

inline bool isAutotile(const QString& id) noexcept
{
    return isAutotile(QStringView(id));
}

inline bool isScrolling(QStringView id) noexcept
{
    // Exact compare, not startsWith: unlike AutotilePrefix, this sentinel
    // carries no payload. "scrolling:foo" is NOT a valid assignment id, and
    // prefix matching would classify it as Scrolling while silently dropping
    // the "foo" in every consumer.
    return id == ScrollingId;
}

inline bool isScrolling(const QString& id) noexcept
{
    return isScrolling(QStringView(id));
}

/// Zero-allocation view of the algorithm id inside an autotile preview id.
/// The returned view borrows storage from @p id and must not outlive it.
inline QStringView extractAlgorithmIdView(QStringView id)
{
    if (!isAutotile(id)) {
        qWarning("PhosphorLayout::LayoutId::extractAlgorithmIdView called with non-autotile id: %s",
                 qUtf8Printable(id.toString()));
        return {};
    }
    return payloadOfView(id);
}

/// Extract the algorithm id portion from an autotile preview id.
/// Callers are expected to check @c isAutotile first. Passing a non-autotile
/// id here is a contract violation. We warn and return an empty string so
/// the misuse is loud rather than silent, but remain graceful in release.
inline QString extractAlgorithmId(const QString& id)
{
    if (!isAutotile(id)) {
        qWarning("PhosphorLayout::LayoutId::extractAlgorithmId called with non-autotile id: %s", qUtf8Printable(id));
        return QString();
    }
    return payloadOf(id);
}

inline QString makeAutotileId(const QString& algorithmId)
{
    // Empty algorithmId is a legitimate caller intent: "autotile mode, let
    // the engine pick the default algorithm". Returning the bare prefix
    // "autotile:" round-trips cleanly through isAutotile and extractAlgorithmId.
    return makePrefixed(ModeId::Autotile, algorithmId);
}

// ── The scrolling FAMILY: rules-visible template stamp ──────────────────────
//
// Two id namespaces share the "scrolling:" spelling and must not be mixed:
//
//  - ASSIGNMENT ids are always the bare sentinel. isScrolling stays an exact
//    compare, the cascade round-trips a payload-free id, and nothing on the
//    D-Bus assignment surface ever carries a prefixed form.
//  - The rules-visible WindowQuery::activeLayout value on a Scrolling context
//    is the PREFIXED "scrolling:<templateUuid>" when the context resolves a
//    template layout, and the bare sentinel when it does not — parity with
//    autotile's "autotile:<algorithmId>" stamp, so a rule can target one
//    specific template the way it targets one algorithm. Only the query
//    stamp in LayoutRegistry's context resolvers produces this form.

/// Prefix test over the whole scrolling family: the bare sentinel AND the
/// prefixed template stamp. This is the RULES-SIDE classifier; assignment
/// classification stays with the exact-compare @c isScrolling above.
inline bool isScrollingFamily(QStringView id) noexcept
{
    return hasModePrefix(id, ModeId::Scrolling);
}

inline bool isScrollingFamily(const QString& id) noexcept
{
    return isScrollingFamily(QStringView(id));
}

/// Zero-allocation view of the template UUID inside a scrolling-family id.
/// The returned view borrows storage from @p id and must not outlive it.
inline QStringView extractTemplateIdView(QStringView id)
{
    if (!isScrollingFamily(id)) {
        qWarning("PhosphorLayout::LayoutId::extractTemplateIdView called with non-scrolling id: %s",
                 qUtf8Printable(id.toString()));
        return {};
    }
    return payloadOfView(id);
}

/// Build the rules-visible template stamp. An empty @p templateLayoutId
/// round-trips to the bare sentinel, mirroring makeAutotileId's empty-payload
/// contract.
inline QString makeScrollingId(const QString& templateLayoutId)
{
    return makePrefixed(ModeId::Scrolling, templateLayoutId);
}

/// Extract the template layout UUID from a scrolling-family id. Mirrors
/// extractAlgorithmId's contract: callers check @c isScrollingFamily first;
/// a non-family id warns and returns empty, the bare sentinel returns empty
/// silently.
inline QString extractTemplateId(const QString& id)
{
    if (!isScrollingFamily(id)) {
        qWarning("PhosphorLayout::LayoutId::extractTemplateId called with non-scrolling id: %s", qUtf8Printable(id));
        return QString();
    }
    return payloadOf(id);
}

} // namespace LayoutId
} // namespace PhosphorLayout
