// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// The keys of a section's entry in ApplicationController::extensionsFor(),
// which ModuleHost writes and ExtensionSlotModel and TabExtensionModel read.
// One spelling for both sides, so a key renamed on one side cannot leave the
// other reading a key nobody writes. Private: QML reads the entry through
// ExtensionSlotModel's and TabExtensionModel's roles, whose names are a
// separate contract.

#include <QLatin1String>
#include <QString>

namespace PhosphorControl::ModuleExtensionEntry {

/// The section's scoped id, `<module>:<extension>`.
inline constexpr QLatin1String Id("id");
inline constexpr QLatin1String ModuleId("moduleId");
inline constexpr QLatin1String ModuleName("moduleName");
/// The section's own name.
inline constexpr QLatin1String Name("name");
/// Optional icon name for the extension (for example on a tab button).
inline constexpr QLatin1String Icon("icon");
/// Integer sort order declared by the extension's metadata.
inline constexpr QLatin1String Order("order");
/// A page of the section's module, else the page of
/// ModuleHost::setModulesPage(), empty when neither is in the sidebar.
inline constexpr QLatin1String ModulePageId("modulePageId");
/// The text of the button that opens the page of ModuleHost::setModulesPage().
/// Not there for a page of the section's module.
inline constexpr QLatin1String ModulePageAction("modulePageAction");
/// Set once the section's module is loaded and its domain is alive.
inline constexpr QLatin1String QmlSource("qmlSource");
inline constexpr QLatin1String Domain("domain");
/// Set, and true, when the section's module failed or was turned off.
inline constexpr QLatin1String ModuleFailed("moduleFailed");
/// Set, and true, when the section's module was turned off after a crash.
inline constexpr QLatin1String DisabledAfterCrash("disabledAfterCrash");
/// Present exactly when the section cannot be shown, holding why.
inline constexpr QLatin1String Error("error");

inline const QString& keyId()
{
    static const QString k(Id);
    return k;
}
inline const QString& keyModuleId()
{
    static const QString k(ModuleId);
    return k;
}
inline const QString& keyModuleName()
{
    static const QString k(ModuleName);
    return k;
}
inline const QString& keyName()
{
    static const QString k(Name);
    return k;
}
inline const QString& keyIcon()
{
    static const QString k(Icon);
    return k;
}
inline const QString& keyOrder()
{
    static const QString k(Order);
    return k;
}
inline const QString& keyModulePageId()
{
    static const QString k(ModulePageId);
    return k;
}
inline const QString& keyModulePageAction()
{
    static const QString k(ModulePageAction);
    return k;
}
inline const QString& keyQmlSource()
{
    static const QString k(QmlSource);
    return k;
}
inline const QString& keyDomain()
{
    static const QString k(Domain);
    return k;
}
inline const QString& keyModuleFailed()
{
    static const QString k(ModuleFailed);
    return k;
}
inline const QString& keyDisabledAfterCrash()
{
    static const QString k(DisabledAfterCrash);
    return k;
}
inline const QString& keyError()
{
    static const QString k(Error);
    return k;
}

} // namespace PhosphorControl::ModuleExtensionEntry
