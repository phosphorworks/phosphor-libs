// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/WindowQuery.h>

#include <PhosphorRules/FieldRegistry.h>

namespace PhosphorRules {

bool WindowQuery::hasWindow() const
{
    static_assert(BuiltinFieldCount == 38, "Update WindowQuery::hasWindow() when adding a built-in Field");
    if (appId || windowClass || title || windowRole || desktopFile || pid || windowType || isSticky || isFullscreen
        || isMinimized || isMaximized || isFocused || isTransient || isNotification || width || height || keepAbove
        || keepBelow || skipTaskbar || skipPager || skipSwitcher || isModal || hasDecoration || isResizable || isMovable
        || isMaximizable || positionX || positionY || captionNormal || windowTag) {
        return true;
    }
    if (registeredValues.isEmpty()) {
        return false;
    }
    const FieldRegistry& registry = FieldRegistry::instance();
    for (auto it = registeredValues.constBegin(); it != registeredValues.constEnd(); ++it) {
        const FieldDefinition* definition = registry.find(it.key());
        if (definition && definition->source == FieldSource::Window) {
            return true;
        }
    }
    return false;
}

std::optional<QVariant> WindowQuery::valueForField(Field field) const
{
    switch (field) {
    case Field::AppId:
        return appId ? std::optional<QVariant>(*appId) : std::nullopt;
    case Field::WindowClass:
        return windowClass ? std::optional<QVariant>(*windowClass) : std::nullopt;
    case Field::DesktopFile:
        return desktopFile ? std::optional<QVariant>(*desktopFile) : std::nullopt;
    case Field::WindowRole:
        return windowRole ? std::optional<QVariant>(*windowRole) : std::nullopt;
    case Field::Title:
        return title ? std::optional<QVariant>(*title) : std::nullopt;
    case Field::Pid:
        return pid ? std::optional<QVariant>(*pid) : std::nullopt;
    case Field::WindowType:
        return windowType ? std::optional<QVariant>(static_cast<int>(*windowType)) : std::nullopt;
    case Field::IsSticky:
        return isSticky ? std::optional<QVariant>(*isSticky) : std::nullopt;
    case Field::IsFullscreen:
        return isFullscreen ? std::optional<QVariant>(*isFullscreen) : std::nullopt;
    case Field::IsMinimized:
        return isMinimized ? std::optional<QVariant>(*isMinimized) : std::nullopt;
    case Field::ScreenId:
        return std::optional<QVariant>(screenId);
    case Field::VirtualDesktop:
        return std::optional<QVariant>(virtualDesktop);
    case Field::Activity:
        return std::optional<QVariant>(activity);
    case Field::ScreenOrientation:
        return std::optional<QVariant>(screenOrientation);
    case Field::ColorScheme:
        return std::optional<QVariant>(colorScheme);
    case Field::ScreenWidth:
        return screenWidth ? std::optional<QVariant>(*screenWidth) : std::nullopt;
    case Field::ScreenHeight:
        return screenHeight ? std::optional<QVariant>(*screenHeight) : std::nullopt;
    case Field::ScreenAspectRatio:
        return std::optional<QVariant>(screenAspectRatio);
    case Field::IsMaximized:
        return isMaximized ? std::optional<QVariant>(*isMaximized) : std::nullopt;
    case Field::IsFocused:
        return isFocused ? std::optional<QVariant>(*isFocused) : std::nullopt;
    case Field::IsTransient:
        return isTransient ? std::optional<QVariant>(*isTransient) : std::nullopt;
    case Field::IsNotification:
        return isNotification ? std::optional<QVariant>(*isNotification) : std::nullopt;
    case Field::Width:
        return width ? std::optional<QVariant>(*width) : std::nullopt;
    case Field::Height:
        return height ? std::optional<QVariant>(*height) : std::nullopt;
    case Field::KeepAbove:
        return keepAbove ? std::optional<QVariant>(*keepAbove) : std::nullopt;
    case Field::KeepBelow:
        return keepBelow ? std::optional<QVariant>(*keepBelow) : std::nullopt;
    case Field::SkipTaskbar:
        return skipTaskbar ? std::optional<QVariant>(*skipTaskbar) : std::nullopt;
    case Field::SkipPager:
        return skipPager ? std::optional<QVariant>(*skipPager) : std::nullopt;
    case Field::SkipSwitcher:
        return skipSwitcher ? std::optional<QVariant>(*skipSwitcher) : std::nullopt;
    case Field::IsModal:
        return isModal ? std::optional<QVariant>(*isModal) : std::nullopt;
    case Field::HasDecoration:
        return hasDecoration ? std::optional<QVariant>(*hasDecoration) : std::nullopt;
    case Field::IsResizable:
        return isResizable ? std::optional<QVariant>(*isResizable) : std::nullopt;
    case Field::IsMovable:
        return isMovable ? std::optional<QVariant>(*isMovable) : std::nullopt;
    case Field::IsMaximizable:
        return isMaximizable ? std::optional<QVariant>(*isMaximizable) : std::nullopt;
    case Field::PositionX:
        return positionX ? std::optional<QVariant>(*positionX) : std::nullopt;
    case Field::PositionY:
        return positionY ? std::optional<QVariant>(*positionY) : std::nullopt;
    case Field::CaptionNormal:
        return captionNormal ? std::optional<QVariant>(*captionNormal) : std::nullopt;
    case Field::WindowTag:
        return windowTag ? std::optional<QVariant>(*windowTag) : std::nullopt;
    }
    if (isBuiltinField(field)) {
        return std::nullopt;
    }
    const FieldDefinition* definition = FieldRegistry::instance().find(field);
    if (!definition) {
        return std::nullopt;
    }
    const auto it = registeredValues.constFind(field);
    if (it != registeredValues.constEnd()) {
        return *it;
    }
    if (definition->defaultValue.isValid()) {
        return definition->defaultValue;
    }
    return std::nullopt;
}

} // namespace PhosphorRules
