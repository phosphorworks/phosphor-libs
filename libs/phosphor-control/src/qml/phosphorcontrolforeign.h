// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorControl/AccessibleExpansion.h>
#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ConfigPageController.h>
#include <PhosphorControl/ExtensionSlotModel.h>
#include <PhosphorControl/FontFamilies.h>
#include <PhosphorControl/LocalizedContext.h>
#include <PhosphorControl/ModuleHost.h>
#include <PhosphorControl/ModulePlaceholderPage.h>
#include <PhosphorControl/ModuleReleaseNotes.h>
#include <PhosphorControl/Notice.h>
#include <PhosphorControl/PageController.h>
#include <PhosphorControl/PageRegistry.h>
#include <PhosphorControl/PageToggle.h>
#include <PhosphorControl/ShortcutTableModel.h>
#include <PhosphorControl/SidebarRows.h>
#include <PhosphorControl/StagingDomain.h>
#include <PhosphorControl/TabExtensionModel.h>

#include <QObject>
#include <QtQml/qqmlregistration.h>

// The types of the PhosphorControl library in the org.phosphor.control QML
// module. Each one is a foreign type: the class stays in the shared library,
// so a host, the QML engine and each control module plugin use the same copy
// of its code and of its meta-object.

namespace PhosphorControl::QmlForeign {

struct AccessibleExpansionForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::AccessibleExpansion)
    QML_NAMED_ELEMENT(AccessibleExpansion)
};

struct ApplicationControllerForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ApplicationController)
    QML_NAMED_ELEMENT(ApplicationController)
    QML_UNCREATABLE("ApplicationController is constructed in C++.")
};

struct ConfigPageControllerForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ConfigPageController)
    QML_NAMED_ELEMENT(ConfigPageController)
    QML_UNCREATABLE("ConfigPageController is created in C++ with the data of its page.")
};

struct ExtensionSlotModelForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ExtensionSlotModel)
    QML_NAMED_ELEMENT(ExtensionSlotModel)
};

struct FontFamiliesForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::FontFamilies)
    QML_NAMED_ELEMENT(FontFamilies)
};

struct LocalizedContextForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::LocalizedContext)
    QML_NAMED_ELEMENT(LocalizedContext)
};

struct ModuleHostForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ModuleHost)
    QML_NAMED_ELEMENT(ModuleHost)
    QML_UNCREATABLE("ModuleHost is created in C++ with an ApplicationController.")
};

struct ModulePlaceholderPageForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ModulePlaceholderPage)
    QML_NAMED_ELEMENT(ModulePlaceholderPage)
    QML_UNCREATABLE("ModulePlaceholderPage is an abstract base; ModuleHost creates the placeholders.")
};

struct ModuleReleaseNotesForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ModuleReleaseNotes)
    QML_NAMED_ELEMENT(ModuleReleaseNotes)
    QML_UNCREATABLE("ModuleReleaseNotes is created in C++ with a ModuleHost.")
};

struct NoticeForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::Notice)
    QML_NAMED_ELEMENT(Notice)
    QML_UNCREATABLE("Notice is created in C++ by the object that owns it.")
};

struct PageControllerForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::PageController)
    QML_NAMED_ELEMENT(PageController)
    QML_UNCREATABLE("PageController is an abstract base; subclass in C++.")
};

struct PageRegistryForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::PageRegistry)
    QML_NAMED_ELEMENT(PageRegistry)
    QML_UNCREATABLE("PageRegistry is owned by ApplicationController.")
};

struct PageToggleForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::PageToggle)
    QML_NAMED_ELEMENT(PageToggle)
    QML_UNCREATABLE("PageToggle is created in C++ by the object that owns it.")
};

struct ShortcutTableModelForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::ShortcutTableModel)
    QML_NAMED_ELEMENT(ShortcutTableModel)
};

struct SidebarRowsForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::SidebarRows)
    QML_NAMED_ELEMENT(SidebarRows)
};

struct StagingDomainForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::StagingDomain)
    QML_NAMED_ELEMENT(StagingDomain)
    QML_UNCREATABLE("StagingDomain is an abstract base; subclass in C++.")
};

struct TabExtensionModelForeign
{
    Q_GADGET
    QML_FOREIGN(PhosphorControl::TabExtensionModel)
    QML_NAMED_ELEMENT(TabExtensionModel)
};

} // namespace PhosphorControl::QmlForeign
