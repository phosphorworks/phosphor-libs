// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorProtocol/WindowTypeEnum.h>

#include <QHash>
#include <QString>
#include <QVariant>

#include <optional>

#include "MatchTypes.h"
#include "phosphorrules_export.h"

namespace PhosphorRules {

/**
 * @brief The evaluation input — an attribute bag matched against a
 *        MatchExpression.
 *
 * Window attributes are `std::optional`: absent when evaluating a windowless
 * context query (zone-assignment resolution). A predicate over an absent
 * window field evaluates `false`, so a POSITIVE window-property leaf is
 * naturally inert during context resolution — no special-casing in the
 * evaluator. That inertness does NOT extend to negation: `none{}` matches when
 * no child matched, so a NEGATED leaf over an absent field matches
 * unconditionally. The context resolvers therefore exclude rules that negate
 * any Window-sourced field, via MatchExpression::negatesAnyField over
 * windowSourcedFields().
 *
 * Context attributes are present even for a windowless context query, with
 * two exceptions: `screenWidth` and `screenHeight` are optional and absent
 * when unknown. `virtualDesktop == 0` means "all desktops" (a sticky window);
 * empty `activity` means "all activities".
 *
 * A registered field (FieldRegistry.h) has no member here. Its value is in
 * @ref registeredValues, keyed by the field id. A registered field with no
 * value reads its definition's default value, or is absent.
 */
struct PHOSPHORRULES_EXPORT WindowQuery
{
    // ── Window attributes — absent during windowless context resolution ──
    std::optional<QString> appId;
    std::optional<QString> windowClass;
    std::optional<QString> title;
    std::optional<QString> windowRole;
    std::optional<QString> desktopFile;
    std::optional<int> pid;
    std::optional<PhosphorProtocol::WindowType> windowType;
    std::optional<bool> isSticky;
    std::optional<bool> isFullscreen;
    std::optional<bool> isMinimized;
    std::optional<bool> isMaximized;
    std::optional<bool> isFocused;
    std::optional<bool> isTransient; ///< dialog/utility/popup/menu/tooltip/splash family, or has a transient parent
    std::optional<bool> isNotification; ///< notification / critical-notification / on-screen-display surface
    std::optional<int> width; ///< frame width in px
    std::optional<int> height; ///< frame height in px
    std::optional<bool> keepAbove; ///< window set to stay above others
    std::optional<bool> keepBelow; ///< window set to stay below others
    std::optional<bool> skipTaskbar; ///< hidden from the taskbar
    std::optional<bool> skipPager; ///< hidden from the pager
    std::optional<bool> skipSwitcher; ///< hidden from the window switcher
    std::optional<bool> isModal; ///< modal dialog
    std::optional<bool> hasDecoration; ///< has a server-side title-bar / border
    std::optional<bool> isResizable; ///< window can be resized
    std::optional<bool> isMovable; ///< window can be moved
    std::optional<bool> isMaximizable; ///< window can be maximized
    std::optional<int> positionX; ///< frame left edge X in px
    std::optional<int> positionY; ///< frame top edge Y in px
    std::optional<QString> captionNormal; ///< title without the WM-added app-name suffix
    std::optional<QString> windowTag; ///< the toplevel's tag (xdg-toplevel-tag-v1); empty when the app gives none

    // ── Context attributes — always present (except the two optionals below) ──
    QString screenId;
    int virtualDesktop = 0; ///< 0 = all desktops
    QString activity; ///< empty = all activities
    QString
        screenOrientation; ///< "portrait" / "landscape" of the resolving screen; empty = unknown (no geometry provider)
    QString colorScheme; ///< "light" / "dark" system color scheme; empty = unknown (no provider)
    QString screenAspectRatio; ///< nearest common aspect ratio of the resolving screen ("16:9", "32:9", …);
                               ///< empty = the size is unknown

    /// The resolving screen's size in DEVICE pixels (its mode, not the scaled
    /// logical size). Optional because there is no width that means
    /// "unknown", so each is engaged only where a size provider answered and
    /// absent otherwise. Absence makes a POSITIVE size leaf false; a negated
    /// one inverts and matches, which is why the context resolvers refuse a
    /// rule negating a size field while the size is unknown.
    std::optional<int> screenWidth;
    std::optional<int> screenHeight;

    /// The values of registered fields, keyed by field id. A value of the
    /// field's own kind: QString, bool or int. A key that is not a registered
    /// field is ignored.
    QHash<Field, QVariant> registeredValues;

    /// True if any window attribute is set, built-in or registered: i.e. this
    /// is a per-window query rather than a windowless context query.
    bool hasWindow() const;

    /**
     * @brief Resolve @p field to its current value.
     *
     * Returns an engaged QVariant for present attributes; an empty
     * `std::optional` for an absent attribute (which a predicate treats as a
     * non-match). Built-in context fields always resolve, except the two
     * optional ones (screenWidth, screenHeight) while disengaged. A registered
     * field resolves to its value in @ref registeredValues, else to its
     * definition's default value, else it is absent. An unknown field is
     * absent.
     *
     * Bool flags resolve to `bool`, numeric fields to `int`, the window
     * type to its underlying `int` (so `Equals` comparisons are uniform),
     * everything else to `QString`.
     */
    std::optional<QVariant> valueForField(Field field) const;
};

} // namespace PhosphorRules
