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
    constexpr auto toVariant = [](const auto& value) {
        return QVariant(value);
    };
    switch (field) {
    case Field::AppId:
        return appId.transform(toVariant);
    case Field::WindowClass:
        return windowClass.transform(toVariant);
    case Field::DesktopFile:
        return desktopFile.transform(toVariant);
    case Field::WindowRole:
        return windowRole.transform(toVariant);
    case Field::Title:
        return title.transform(toVariant);
    case Field::Pid:
        return pid.transform(toVariant);
    case Field::WindowType:
        return windowType.transform([](PhosphorProtocol::WindowType type) {
            return QVariant(static_cast<int>(type));
        });
    case Field::IsSticky:
        return isSticky.transform(toVariant);
    case Field::IsFullscreen:
        return isFullscreen.transform(toVariant);
    case Field::IsMinimized:
        return isMinimized.transform(toVariant);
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
        return screenWidth.transform(toVariant);
    case Field::ScreenHeight:
        return screenHeight.transform(toVariant);
    case Field::ScreenAspectRatio:
        return std::optional<QVariant>(screenAspectRatio);
    case Field::IsMaximized:
        return isMaximized.transform(toVariant);
    case Field::IsFocused:
        return isFocused.transform(toVariant);
    case Field::IsTransient:
        return isTransient.transform(toVariant);
    case Field::IsNotification:
        return isNotification.transform(toVariant);
    case Field::Width:
        return width.transform(toVariant);
    case Field::Height:
        return height.transform(toVariant);
    case Field::KeepAbove:
        return keepAbove.transform(toVariant);
    case Field::KeepBelow:
        return keepBelow.transform(toVariant);
    case Field::SkipTaskbar:
        return skipTaskbar.transform(toVariant);
    case Field::SkipPager:
        return skipPager.transform(toVariant);
    case Field::SkipSwitcher:
        return skipSwitcher.transform(toVariant);
    case Field::IsModal:
        return isModal.transform(toVariant);
    case Field::HasDecoration:
        return hasDecoration.transform(toVariant);
    case Field::IsResizable:
        return isResizable.transform(toVariant);
    case Field::IsMovable:
        return isMovable.transform(toVariant);
    case Field::IsMaximizable:
        return isMaximizable.transform(toVariant);
    case Field::PositionX:
        return positionX.transform(toVariant);
    case Field::PositionY:
        return positionY.transform(toVariant);
    case Field::CaptionNormal:
        return captionNormal.transform(toVariant);
    case Field::WindowTag:
        return windowTag.transform(toVariant);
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
