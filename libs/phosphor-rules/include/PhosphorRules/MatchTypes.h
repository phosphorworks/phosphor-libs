// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QLatin1StringView>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringView>

#include <cmath>
#include <optional>

#include "phosphorrules_export.h"

namespace PhosphorRules {

/// Match fields. Each names one attribute of a WindowQuery: either a window
/// property (absent during a windowless context query) or a context attribute
/// (present during context resolution, except the optional screenWidth and
/// screenHeight, each absent when unknown). A predicate over an absent field
/// evaluates false, which is what makes window-property rules naturally inert
/// during context resolution without special-casing.
///
/// The enumerators are the built-in fields: the window and context attributes
/// that every window manager has. A consumer adds the terms of its own domain
/// as registered fields (FieldRegistry.h), with an id at or above
/// @ref FirstRegisteredField. A `Field` value is therefore either one of the
/// enumerators below or a registered id.
enum class Field : int {
    // ── Window properties [0, 29] ────────────────────────────────────────
    AppId = 0,
    WindowClass = 1,
    DesktopFile = 2,
    WindowRole = 3,
    Pid = 4,
    Title = 5,
    WindowType = 6,
    IsSticky = 7,
    IsFullscreen = 8,
    IsMinimized = 9,
    ScreenId = 10, ///< context, always present
    VirtualDesktop = 11, ///< context, always present
    Activity = 12, ///< context, always present
    IsMaximized = 13,
    IsFocused = 14,
    IsTransient = 15,
    IsNotification = 16,
    Width = 17,
    Height = 18,
    KeepAbove = 19,
    KeepBelow = 20,
    SkipTaskbar = 21,
    SkipPager = 22,
    SkipSwitcher = 23,
    IsModal = 24,
    HasDecoration = 25,
    IsResizable = 26,
    PositionX = 27,
    PositionY = 28,
    CaptionNormal = 29,
    // ── Window capability fields [30, 31] ────────────────────────────────
    IsMovable = 30, ///< window can be moved
    IsMaximizable = 31, ///< window can be maximized
    // ── Context screen-orientation field [32] ────────────────────────────
    ScreenOrientation = 32, ///< context: "portrait" / "landscape" of the resolving screen
    // ── Context color-scheme field [33] ─────────────────────────────────
    ColorScheme = 33, ///< context: "light" / "dark" system color scheme, session-wide
    // ── Context screen-size fields [34, 36] ──────────────────────────────
    ScreenWidth = 34, ///< context: the resolving screen's width in device pixels
    ScreenHeight = 35, ///< context: the resolving screen's height in device pixels
    ScreenAspectRatio = 36, ///< context: the resolving screen's nearest common aspect ratio ("16:9", "32:9", …)
    // ── Window tag field [37] ────────────────────────────────────────────
    WindowTag = 37, ///< the tag the app gives a toplevel (xdg-toplevel-tag-v1); empty when it gives none
};

/// The number of built-in `Field` enumerators. The built-in fields are the
/// contiguous range `[0, BuiltinFieldCount)`. Bump this whenever an enumerator
/// is added. Registered fields are not counted: see @ref allFields.
inline constexpr int BuiltinFieldCount = static_cast<int>(Field::WindowTag) + 1;

/// The lowest id of a registered field. A consumer picks the ids of its fields
/// at or above it, so that they cannot collide with a built-in field that a
/// later version of this library adds. FieldRegistry refuses an id below it.
inline constexpr int FirstRegisteredField = 1024;

/// One entry of the `Field::ScreenAspectRatio` vocabulary: the token a rule
/// compares against and the width-over-height ratio it stands for.
struct AspectRatioToken
{
    QLatin1StringView token;
    double ratio;
};

/// The complete `Field::ScreenAspectRatio` vocabulary, landscape first and then
/// the portrait forms a rotated monitor reports. The names are the ones monitors
/// are sold under, so "21:9" stands for the whole ultrawide family (2560x1080,
/// 3440x1440, 3840x1600) rather than for exactly 2.333.
inline constexpr AspectRatioToken kAspectRatioTokens[] = {
    {QLatin1StringView("1:1"), 1.0},           {QLatin1StringView("5:4"), 5.0 / 4.0},
    {QLatin1StringView("4:3"), 4.0 / 3.0},     {QLatin1StringView("3:2"), 3.0 / 2.0},
    {QLatin1StringView("16:10"), 16.0 / 10.0}, {QLatin1StringView("16:9"), 16.0 / 9.0},
    {QLatin1StringView("21:9"), 21.0 / 9.0},   {QLatin1StringView("32:10"), 32.0 / 10.0},
    {QLatin1StringView("32:9"), 32.0 / 9.0},   {QLatin1StringView("4:5"), 4.0 / 5.0},
    {QLatin1StringView("3:4"), 3.0 / 4.0},     {QLatin1StringView("2:3"), 2.0 / 3.0},
    {QLatin1StringView("10:16"), 10.0 / 16.0}, {QLatin1StringView("9:16"), 9.0 / 16.0},
    {QLatin1StringView("9:21"), 9.0 / 21.0},   {QLatin1StringView("10:32"), 10.0 / 32.0},
    {QLatin1StringView("9:32"), 9.0 / 32.0},
};

/// The `Field::ScreenAspectRatio` token for a @p width x @p height screen: the
/// vocabulary entry whose ratio is nearest, measured on a log scale so a
/// portrait screen and its landscape twin sit the same distance from their
/// tokens. Empty for a non-positive size, which no token describes. The one
/// derivation every producer (daemon, effect, tests) calls.
inline QString aspectRatioTokenFor(int width, int height)
{
    if (width <= 0 || height <= 0) {
        return QString();
    }
    const double logRatio = std::log(double(width) / double(height));
    const AspectRatioToken* best = nullptr;
    double bestDistance = 0.0;
    for (const AspectRatioToken& candidate : kAspectRatioTokens) {
        const double distance = std::abs(logRatio - std::log(candidate.ratio));
        if (!best || distance < bestDistance) {
            best = &candidate;
            bestDistance = distance;
        }
    }
    return QString(best->token);
}

/// The `Field::ScreenOrientation` token for a @p width x @p height screen:
/// "portrait" when it is taller than wide and "landscape" otherwise, so a
/// square screen is landscape. Empty for a non-positive size, like
/// @ref aspectRatioTokenFor. The one derivation every producer (daemon,
/// effect, settings) calls.
inline QString orientationTokenFor(int width, int height)
{
    if (width <= 0 || height <= 0) {
        return QString();
    }
    return height > width ? QStringLiteral("portrait") : QStringLiteral("landscape");
}

// ── Field descriptor table ──────────────────────────────────────────────────
// Single source of truth for every built-in field's wire string, value-kind,
// and source classification. Adding a built-in field: append an enum value
// above, bump BuiltinFieldCount, and add one row here. A registered field
// carries the same data in its FieldDefinition (FieldRegistry.h). The
// classifier functions below answer for both.

/// Value-kind of a field's payload in a WindowQuery.
enum class FieldType : int {
    String, ///< QString-valued (operators: Equals/Contains/StartsWith/EndsWith/Regex)
    Bool, ///< bool-valued (operator: Equals)
    Int, ///< int-valued (operators: Equals/GreaterThan/LessThan)
    Enum, ///< enum-as-int (WindowType), Equals only
};

/// Whether a field is a window property or a context attribute.
enum class FieldSource : int {
    Window, ///< absent during windowless context queries
    Context, ///< resolvable during a windowless context query (screen / desktop /
             ///< activity / screen orientation / color scheme / aspect ratio are
             ///< always set; the screen width and height are optional and absent
             ///< when unknown)
};

/// Compile-time descriptor for one built-in Field.
struct FieldDescriptor
{
    Field field;
    QLatin1StringView wire;
    FieldType type;
    FieldSource source;
};

/// The built-in field table, indexed by `static_cast<int>(field)`.
inline constexpr FieldDescriptor kFieldTable[] = {
    // [0, 29] — Generic window properties
    {Field::AppId, QLatin1StringView("appId"), FieldType::String, FieldSource::Window},
    {Field::WindowClass, QLatin1StringView("windowClass"), FieldType::String, FieldSource::Window},
    {Field::DesktopFile, QLatin1StringView("desktopFile"), FieldType::String, FieldSource::Window},
    {Field::WindowRole, QLatin1StringView("windowRole"), FieldType::String, FieldSource::Window},
    {Field::Pid, QLatin1StringView("pid"), FieldType::Int, FieldSource::Window},
    {Field::Title, QLatin1StringView("title"), FieldType::String, FieldSource::Window},
    {Field::WindowType, QLatin1StringView("windowType"), FieldType::Enum, FieldSource::Window},
    {Field::IsSticky, QLatin1StringView("isSticky"), FieldType::Bool, FieldSource::Window},
    {Field::IsFullscreen, QLatin1StringView("isFullscreen"), FieldType::Bool, FieldSource::Window},
    {Field::IsMinimized, QLatin1StringView("isMinimized"), FieldType::Bool, FieldSource::Window},
    {Field::ScreenId, QLatin1StringView("screenId"), FieldType::String, FieldSource::Context},
    {Field::VirtualDesktop, QLatin1StringView("virtualDesktop"), FieldType::Int, FieldSource::Context},
    {Field::Activity, QLatin1StringView("activity"), FieldType::String, FieldSource::Context},
    {Field::IsMaximized, QLatin1StringView("isMaximized"), FieldType::Bool, FieldSource::Window},
    {Field::IsFocused, QLatin1StringView("isFocused"), FieldType::Bool, FieldSource::Window},
    {Field::IsTransient, QLatin1StringView("isTransient"), FieldType::Bool, FieldSource::Window},
    {Field::IsNotification, QLatin1StringView("isNotification"), FieldType::Bool, FieldSource::Window},
    {Field::Width, QLatin1StringView("width"), FieldType::Int, FieldSource::Window},
    {Field::Height, QLatin1StringView("height"), FieldType::Int, FieldSource::Window},
    {Field::KeepAbove, QLatin1StringView("keepAbove"), FieldType::Bool, FieldSource::Window},
    {Field::KeepBelow, QLatin1StringView("keepBelow"), FieldType::Bool, FieldSource::Window},
    {Field::SkipTaskbar, QLatin1StringView("skipTaskbar"), FieldType::Bool, FieldSource::Window},
    {Field::SkipPager, QLatin1StringView("skipPager"), FieldType::Bool, FieldSource::Window},
    {Field::SkipSwitcher, QLatin1StringView("skipSwitcher"), FieldType::Bool, FieldSource::Window},
    {Field::IsModal, QLatin1StringView("isModal"), FieldType::Bool, FieldSource::Window},
    {Field::HasDecoration, QLatin1StringView("hasDecoration"), FieldType::Bool, FieldSource::Window},
    {Field::IsResizable, QLatin1StringView("isResizable"), FieldType::Bool, FieldSource::Window},
    {Field::PositionX, QLatin1StringView("positionX"), FieldType::Int, FieldSource::Window},
    {Field::PositionY, QLatin1StringView("positionY"), FieldType::Int, FieldSource::Window},
    {Field::CaptionNormal, QLatin1StringView("captionNormal"), FieldType::String, FieldSource::Window},
    // [30, 31] — Window capability flags (can the window be moved / maximized).
    // Window-sourced like IsResizable, so inert during windowless context queries.
    {Field::IsMovable, QLatin1StringView("isMovable"), FieldType::Bool, FieldSource::Window},
    {Field::IsMaximizable, QLatin1StringView("isMaximizable"), FieldType::Bool, FieldSource::Window},
    // [32] — Screen orientation ("portrait" / "landscape") of the screen being
    // resolved. String-valued (Equals against the token) and Context-sourced so
    // it is present during windowless context resolution — which lets an
    // orientation rule drive the per-context overrides (gaps, lock, overlay,
    // tiling and scrolling params, OSD) for a rotated monitor, and the
    // layout/algorithm assignment itself: LayoutRegistry::resolveAssignmentEntry
    // stamps it and lets any rule carrying an assignment slot action compete.
    //
    // What a non-dimension context field does NOT do is take part in the
    // per-context projections of a consumer's context-rule bridge, which
    // classifies a match pinning it as a catch-all and refuses it as an
    // assignment, so such a rule is never listed or rebuilt as a plain
    // (screen, desktop, activity) assignment. It wins the cascade through
    // ordinary rule priority instead.
    //
    // Empty when neither a size nor a geometry provider answered. Empty is a
    // PRESENT value, not an absent one: a positive `Equals` leaf is false
    // against it, and a NEGATED leaf would match. LayoutRegistry's context
    // resolvers refuse a rule that negates it while it is empty, so that
    // inversion does not reach them; any other evaluator of an unstamped query
    // (the settings and editor processes wire no provider) still sees it.
    {Field::ScreenOrientation, QLatin1StringView("screenOrientation"), FieldType::String, FieldSource::Context},
    // [33] — The system color scheme, "light" / "dark". String-valued (Equals
    // against the token) and Context-sourced so a scheme rule can drive the
    // per-context override slots — a darker overlay at night, thicker gaps in
    // a light setup — and the layout/algorithm assignment, which stamps it.
    // Like ScreenOrientation above it is a NON-DIMENSION context field: it
    // competes in the cascade through ordinary rule priority, but never takes
    // part in the Monitors page's per-context projections (contextAxisFor
    // classifies a match pinning it as CatchAll and isContextAssignmentRule
    // refuses it).
    //
    // Session-wide, not per-screen: the daemon derives it from the application
    // palette and provides it to the registry, which folds it into every
    // context query AND every cached resolver's key (a scheme flip is a
    // non-rule-set input, exactly like orientation). Empty when no provider is
    // wired, with the same present-but-empty caveat orientation carries: a
    // positive leaf is false there, a negated leaf matches.
    {Field::ColorScheme, QLatin1StringView("colorScheme"), FieldType::String, FieldSource::Context},
    // [34, 36] — The size of the screen being resolved, so one monitor can
    // resolve differently at different resolutions (a super-ultrawide whose
    // split mode halves its width, for one). Width and height are in
    // DEVICE pixels, the output's mode as the display settings report it, not
    // the scaled logical size: a user types the resolution they see there.
    // Int-valued (Equals / GreaterThan / LessThan) and Context-sourced.
    //
    // The aspect ratio is a closed token vocabulary (`kAspectRatioTokens`
    // below), the common ratio NEAREST the screen's own, so "32:9" matches a
    // 5120x1440 panel and "21:9" matches 3440x1440 as well as 2560x1080.
    // Derived from the same device size through `aspectRatioTokenFor`, the one
    // helper every producer calls, so the daemon and the effect cannot round
    // a ratio differently.
    //
    // Like ScreenOrientation these are non-dimension context fields: they drive
    // every context slot including the assignment cascade, through rule
    // priority, but never the Monitors page's per-context projections. While
    // the size is unknown (no size provider wired, or it has no answer for the
    // screen yet) the width and height are ABSENT and the aspect ratio is
    // present-but-empty. Either way a positive leaf is false, and a negated
    // one would match. LayoutRegistry's context resolvers refuse a rule that
    // negates any of the three while the size is unknown, so a "not 32:9" rule
    // waits for a real size instead of firing on every screen; any other
    // evaluator of an unstamped query still sees the inversion.
    {Field::ScreenWidth, QLatin1StringView("screenWidth"), FieldType::Int, FieldSource::Context},
    {Field::ScreenHeight, QLatin1StringView("screenHeight"), FieldType::Int, FieldSource::Context},
    {Field::ScreenAspectRatio, QLatin1StringView("screenAspectRatio"), FieldType::String, FieldSource::Context},
    // [37] — The tag an app gives one of its toplevels (the xdg-toplevel-tag-v1
    // protocol), an identifier that is not translated and stays the same for
    // the same kind of window. It tells apart the windows of one app that
    // share the app id, such as the region selector of a screenshot tool and
    // its main window. Window-sourced. A compositor that does not report tags
    // leaves it absent, and an app that gives no tag reads an empty string.
    {Field::WindowTag, QLatin1StringView("windowTag"), FieldType::String, FieldSource::Window},
};
static_assert(sizeof(kFieldTable) / sizeof(kFieldTable[0]) == static_cast<unsigned>(BuiltinFieldCount),
              "kFieldTable must have one entry per built-in Field");

consteval bool verifyFieldTableOrder()
{
    for (int i = 0; i < BuiltinFieldCount; ++i) {
        if (static_cast<int>(kFieldTable[i].field) != i)
            return false;
    }
    return true;
}
static_assert(verifyFieldTableOrder(), "kFieldTable entries must be in Field enum order");

/// True if @p field is one of the built-in enumerators.
constexpr bool isBuiltinField(Field field)
{
    const int idx = static_cast<int>(field);
    return idx >= 0 && idx < BuiltinFieldCount;
}

/// Match operators. Not every operator is valid against every field —
/// validity is enforced by Predicate::isValid(), not the parser.
enum class Operator : int {
    Equals = 0, ///< case-insensitive for strings, numeric for ints, bool for flags
    Contains = 1, ///< substring, case-insensitive (strings)
    StartsWith = 2, ///< prefix, case-insensitive (strings)
    EndsWith = 3, ///< suffix, case-insensitive (strings)
    Regex = 4, ///< QRegularExpression, precompiled & cached per predicate
    AppIdMatches = 5, ///< segment-aware reverse-DNS match (AppId only)
    GreaterThan = 6, ///< numeric compare (every FieldType::Int field)
    LessThan = 7, ///< numeric compare (every FieldType::Int field)
};

/// The number of distinct `Operator` enumerators. `Operator` is a contiguous
/// range `[0, OperatorCount)`; bump this whenever an enumerator is added.
inline constexpr int OperatorCount = static_cast<int>(Operator::LessThan) + 1;

/// Canonical lowercase wire string for an Operator.
inline QString operatorToString(Operator op)
{
    switch (op) {
    case Operator::Equals:
        return QStringLiteral("equals");
    case Operator::Contains:
        return QStringLiteral("contains");
    case Operator::StartsWith:
        return QStringLiteral("startsWith");
    case Operator::EndsWith:
        return QStringLiteral("endsWith");
    case Operator::Regex:
        return QStringLiteral("regex");
    case Operator::AppIdMatches:
        return QStringLiteral("appIdMatches");
    case Operator::GreaterThan:
        return QStringLiteral("greaterThan");
    case Operator::LessThan:
        return QStringLiteral("lessThan");
    }
    return QStringLiteral("equals");
}

/// Strict parse: an unknown token returns nullopt.
inline std::optional<Operator> operatorFromString(QStringView s)
{
    static constexpr std::pair<QLatin1StringView, Operator> kTable[] = {
        {QLatin1StringView("equals"), Operator::Equals},
        {QLatin1StringView("contains"), Operator::Contains},
        {QLatin1StringView("startsWith"), Operator::StartsWith},
        {QLatin1StringView("endsWith"), Operator::EndsWith},
        {QLatin1StringView("regex"), Operator::Regex},
        {QLatin1StringView("appIdMatches"), Operator::AppIdMatches},
        {QLatin1StringView("greaterThan"), Operator::GreaterThan},
        {QLatin1StringView("lessThan"), Operator::LessThan},
    };
    for (const auto& [token, op] : kTable) {
        if (s.compare(token, Qt::CaseInsensitive) == 0) {
            return op;
        }
    }
    return std::nullopt;
}

// ── Classifier functions (built-in table and FieldRegistry) ─────────────────
// Each answers for a built-in field from kFieldTable and for a registered field
// from its FieldDefinition. A field id that is neither is unknown: it has no
// wire string, no value kind and no source.

/// Canonical wire string for a Field. Empty for an unknown field.
PHOSPHORRULES_EXPORT QString fieldToString(Field field);

/// Strict parse, case-insensitive, of a built-in or registered field. An
/// unknown token returns nullopt.
PHOSPHORRULES_EXPORT std::optional<Field> fieldFromString(QStringView s);

/// The value kind of @p field, or nullopt for an unknown field.
PHOSPHORRULES_EXPORT std::optional<FieldType> fieldType(Field field);

/// True if @p field carries a string value (the four string operators and
/// Regex apply to these; numeric/bool fields do not).
PHOSPHORRULES_EXPORT bool fieldIsString(Field field);

/// True if @p field carries a numeric value.
PHOSPHORRULES_EXPORT bool fieldIsNumeric(Field field);

/// True if @p field carries a boolean value (window-state flags).
PHOSPHORRULES_EXPORT bool fieldIsBool(Field field);

/// True if @p field describes the **context** a window appears in (screen /
/// virtual desktop / activity / screen orientation / color scheme / screen
/// width, height and aspect ratio, and every registered context field) rather
/// than a property of the window itself.
PHOSPHORRULES_EXPORT bool fieldIsContext(Field field);

/// True if @p field is a built-in field or a registered one.
PHOSPHORRULES_EXPORT bool fieldIsKnown(Field field);

/// The operators that a leaf on @p field can use: the registered field's own
/// list, or the operators of its value kind (see FieldType), with
/// AppIdMatches for AppId alone. Empty for an unknown field.
PHOSPHORRULES_EXPORT QList<Operator> operatorsFor(Field field);

/// Every built-in field, then every registered field in id order. A picker
/// that lists the fields iterates this.
PHOSPHORRULES_EXPORT QList<Field> allFields();

/// Every Window-sourced field, built-in and registered, derived from the
/// table and the registry so a new field can never silently miss it. This is
/// the exclusion set the windowless context resolvers pass to
/// MatchExpression::negatesAnyField: an absent window field makes a positive
/// leaf inert (false, by design) but makes a NEGATED leaf match
/// unconditionally, so a context resolver must refuse rules that negate any of
/// these.
/// The set is the registry's own (FieldRegistry::windowSourcedFields): it
/// changes when a field is registered or unregistered.
PHOSPHORRULES_EXPORT const QSet<Field>& windowSourcedFields();

} // namespace PhosphorRules
