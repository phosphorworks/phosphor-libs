# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# PhosphorControl — reusable Qt6/QML/Kirigami settings-app framework
#
# Provides the chrome (window, sidebar, breadcrumbs, footer, page host)
# and orchestration (PageController base, PageRegistry, StagingDomain,
# ApplicationController) that any Qt6/Kirigami settings app can build on,
# so each consumer only writes its own page controllers + QML pages. It
# also hosts control modules: plugins that add their pages lazily
# (ModuleHost, loaded through phosphor-registry's PluginCatalog), with
# PhosphorControlTest (ModuleTestHost) for a module's own CI.
#
# Boundary:
#   - phosphor-config owns the IBackend/IGroup configuration store. This
#     library does NOT duplicate that contract. It links phosphor-config
#     for one thing: ModuleHost keeps the IBackend of each config file control
#     modules share and hands it out (ModuleContext::configBackend).
#     Consumers wire their own ISettings implementation against
#     phosphor-config.
#   - phosphor-shortcuts owns global-shortcut backends. Not included here.
#
# Built standalone or as a subdirectory of Phosphor (or any consumer).

# 3.21 floor: the suite's minimum for PROJECT_IS_TOP_LEVEL. A lower floor
# would fail mid-configure with an empty-variable error instead of a clear
# minimum-version message.
cmake_minimum_required(VERSION 3.21)

set(PHOSPHORCONTROL_VERSION "0.1.0")

# The Qt floor this library requires AND advertises in its generated
# PhosphorControlConfig.cmake. Taken from the top-level QT_MIN_VERSION when built in-tree so
# the two cannot drift, with its own value for a STANDALONE build, where that
# variable does not exist. The fallback is not optional: the Config template
# substitutes this, and an undefined variable expands to nothing and ships a config
# whose find_dependency(Qt6 ...) carries no version floor at all.
if(DEFINED QT_MIN_VERSION)
    set(PHOSPHORCONTROL_QT_MIN ${QT_MIN_VERSION})
else()
    set(PHOSPHORCONTROL_QT_MIN "6.11.0")
endif()

if(NOT PROJECT_VERSION)
    project(PhosphorControl VERSION ${PHOSPHORCONTROL_VERSION} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
endif()

include(GenerateExportHeader)

# Hoist GNUInstallDirs + the KDE_INSTALL_* fallbacks here so every
# install(...) / target_include_directories(... INSTALL_INTERFACE) block
# below has the variables defined unconditionally. Previously this was
# included lazily in three places (around the lib target, around the
# QML install block, and at the start of the install section), each
# guarded by a separate `if(NOT DEFINED ...)` — easy to reorder a way
# that left INSTALL_INTERFACE with an empty path until the third
# include fired.
include(GNUInstallDirs)
if(NOT DEFINED KDE_INSTALL_INCLUDEDIR)
    set(KDE_INSTALL_INCLUDEDIR ${CMAKE_INSTALL_INCLUDEDIR})
endif()
if(NOT DEFINED KDE_INSTALL_LIBDIR)
    set(KDE_INSTALL_LIBDIR ${CMAKE_INSTALL_LIBDIR})
endif()
if(NOT DEFINED KDE_INSTALL_BINDIR)
    set(KDE_INSTALL_BINDIR ${CMAKE_INSTALL_BINDIR})
endif()
if(NOT DEFINED KDE_INSTALL_LIBEXECDIR)
    set(KDE_INSTALL_LIBEXECDIR ${CMAKE_INSTALL_LIBEXECDIR})
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# Dependencies
# ═══════════════════════════════════════════════════════════════════════════════

find_package(Qt6 ${PHOSPHORCONTROL_QT_MIN} REQUIRED COMPONENTS Core DBus Gui Qml Quick)

# phosphor-animation -- PhosphorControlQml links the QML plugin so the
# chrome's org.phosphor.animation imports resolve for consumers. In the
# superbuild the target already exists. A standalone configure finds the
# installed package, which exports the static QML module and its plugin.
if(NOT TARGET PhosphorAnimation::PhosphorAnimationQml)
    find_package(PhosphorAnimation CONFIG REQUIRED)
endif()

# The shared plugin catalog control modules load through. In-tree the target
# already exists; a standalone build finds the installed package.
if(NOT TARGET PhosphorRegistry::PhosphorRegistry)
    find_package(PhosphorRegistry CONFIG REQUIRED)
endif()

# The IBackend that ModuleContext::configBackend hands control modules. In-tree
# the target already exists; a standalone build finds the installed package.
if(NOT TARGET PhosphorConfig::PhosphorConfig)
    find_package(PhosphorConfig CONFIG REQUIRED)
endif()

# Private dependencies of ModuleReleaseNotes: shared release-notes store and
# cross-app suite directory lookups.
if(NOT TARGET PhosphorFsLoader::PhosphorFsLoader)
    find_package(PhosphorFsLoader CONFIG REQUIRED)
endif()
if(NOT TARGET PhosphorPaths::PhosphorPaths)
    find_package(PhosphorPaths CONFIG REQUIRED)
endif()

# Shared-vs-static lib type. SHARED is the LGPL-friendly default: an
# end-user can relink against a modified copy of this library without
# also having to relink the consuming application, satisfying the
# LGPL-2.1's dynamic-linking exemption. Override to OFF only for
# embedded / single-binary builds where the LGPL relinking obligation
# is handled out-of-band (e.g. shipping the .o files alongside the
# binary). A STATIC build cannot host control modules: each module would
# link its own copy of the library.
option(PHOSPHOR_CONTROL_BUILD_SHARED
    "Build phosphor-control as a shared library (LGPL relinking-friendly)"
    ON)
if(PHOSPHOR_CONTROL_BUILD_SHARED)
    set(_phosphor_control_lib_type SHARED)
else()
    set(_phosphor_control_lib_type STATIC)
endif()

# Qt 6.5+ QML policies:
#   QTP0001 — use `:/qt/qml/` as the QML module resource prefix (NEW).
#             Matches the RESOURCE_PREFIX we set on qt_add_qml_module below.
#   QTP0004 — auto-generate qmldir files for QML subdirectories (`qml/`)
#             so module type resolution finds them. Without NEW, Qt warns
#             "You need qmldir files for each extra directory".
qt_policy(SET QTP0001 NEW)
qt_policy(SET QTP0004 NEW)

# ═══════════════════════════════════════════════════════════════════════════════
# Library
# ═══════════════════════════════════════════════════════════════════════════════

set(phosphorcontrol_public_HDRS
    include/PhosphorControl/PhosphorControl.h
    include/PhosphorControl/AccessibleExpansion.h
    include/PhosphorControl/StagingDomain.h
    include/PhosphorControl/PageController.h
    include/PhosphorControl/PageRegistry.h
    include/PhosphorControl/ApplicationController.h
    include/PhosphorControl/LocalizedContext.h
    include/PhosphorControl/DBusBridge.h
    include/PhosphorControl/SearchEntry.h
    include/PhosphorControl/SearchRanker.h
    include/PhosphorControl/ISearchProvider.h
    include/PhosphorControl/SearchController.h
    include/PhosphorControl/ShortcutReference.h
    include/PhosphorControl/ShortcutTable.h
    include/PhosphorControl/ShortcutTableModel.h
    include/PhosphorControl/SidebarRows.h
    include/PhosphorControl/ConfigFileEntry.h
    include/PhosphorControl/ControlModule.h
    include/PhosphorControl/ModuleMetadata.h
    include/PhosphorControl/ModuleContext.h
    include/PhosphorControl/ModuleHost.h
    include/PhosphorControl/ExtensionSlotModel.h
    include/PhosphorControl/TabExtensionModel.h
    include/PhosphorControl/ModulePlaceholderPage.h
    include/PhosphorControl/ModuleReleaseNotes.h
    include/PhosphorControl/ConfigValueSource.h
    include/PhosphorControl/ConfigPageController.h
    include/PhosphorControl/FontFamilies.h
    include/PhosphorControl/Notice.h
    include/PhosphorControl/PageToggle.h
)

set(phosphorcontrol_SRCS
    src/phosphorcontrol.cpp
    src/accessibleexpansion.cpp
    src/stagingdomain.cpp
    src/pagecontroller.cpp
    src/pageregistry.cpp
    src/applicationcontroller.cpp
    # Async state-machine half of ApplicationController. Same class,
    # separate TU, no API change.
    src/applicationcontroller_async.cpp
    src/localizedcontext.cpp
    src/dbusbridge.cpp
    src/searchranker.cpp
    src/searchcontroller.cpp
    src/shortcuttablemodel.cpp
    src/sidebarrows.cpp
    src/modulemetadata.cpp
    src/modulecontext.cpp
    src/modulehost.cpp
    # ModuleHost's load record and its shared config backends, private to the
    # library (moduleloadrecord_p.h, moduleconfigbackends_p.h).
    src/moduleloadrecord.cpp
    src/moduleconfigbackends.cpp
    src/extensionslotmodel.cpp
    src/tabextensionmodel.cpp
    src/moduleplaceholderpage.cpp
    src/modulereleasenotes.cpp
    src/configvaluesource.cpp
    src/configpagecontroller.cpp
    src/configvaluemap_p.h
    src/fontfamilies.cpp
    src/notice.cpp
    src/pagetoggle.cpp
)

# Suppress -Wmissing-include-dirs for Qt-managed AUTOMOC scratch dirs.
# KDECompilerSettings (in the Phosphor parent build) enables the
# warning globally, and qt_add_qml_module adds `<target>_autogen/include`
# to every generated sub-target's -I list (qmltyperegistration, resource
# init, qmlplugin). Those sub-targets carry no Q_OBJECT, so AUTOMOC
# produces nothing and the dir ends up empty or — after `--clean-first`
# — missing entirely, so cc1plus fires before AUTOMOC recreates it.
# Set at DIRECTORY level so every implicitly-generated sub-target picks
# it up without enumerating the ever-changing list by name; placed before
# the first target so it also propagates to the tests/ subdirectory added
# below. Mirrors libs/phosphor-animation, which gives the full rationale.
set_property(DIRECTORY APPEND PROPERTY COMPILE_OPTIONS "-Wno-missing-include-dirs")

add_library(PhosphorControl ${_phosphor_control_lib_type}
    ${phosphorcontrol_public_HDRS}
    ${phosphorcontrol_SRCS}
)

add_library(PhosphorControl::PhosphorControl ALIAS PhosphorControl)

generate_export_header(PhosphorControl
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/phosphorcontrol_export.h
    EXPORT_MACRO_NAME PHOSPHORCONTROL_EXPORT
)

target_include_directories(PhosphorControl
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
)

target_compile_features(PhosphorControl PUBLIC cxx_std_23)

target_link_libraries(PhosphorControl
    PUBLIC
        Qt6::Core
        Qt6::DBus
        # Qt6::Qml is PUBLIC because ConfigPageController.h and
        # LocalizedContext.h name QtQml types.
        Qt6::Qml
        # PUBLIC: ModuleHost.h exposes PluginSeam, PluginSearchPath and
        # RefusedPlugin, the shared plugin catalog's types.
        PhosphorRegistry::PhosphorRegistry
        # PUBLIC: ModuleContext::configBackend hands modules a
        # PhosphorConfig::IBackend.
        PhosphorConfig::PhosphorConfig
    PRIVATE
        # Qt6::Gui is PRIVATE here: moc-generated code on the
        # implementation side may reference QColor/QPalette/etc. through
        # Qt5 compat headers, but the public API in include/PhosphorControl/
        # exposes no Gui types (QObject + QString + QUrl + QList only).
        # Consumers link Qt6::Gui all the same: PhosphorConfig above
        # links it PUBLIC, and passes it on to everything that links this
        # library. The QML targets below also add Gui PUBLIC themselves.
        Qt6::Gui
        PhosphorFsLoader::PhosphorFsLoader
        PhosphorPaths::PhosphorPaths
)

set_target_properties(PhosphorControl PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    UNITY_BUILD OFF
)

# VERSION/SOVERSION apply to SHARED libraries only and are silently
# ignored on STATIC — set them only on the SHARED build so the property
# surface matches what the target actually carries (same principle as
# the PhosphorControlQml STATIC note below).
if(PHOSPHOR_CONTROL_BUILD_SHARED)
    set_target_properties(PhosphorControl PROPERTIES
        VERSION ${PHOSPHORCONTROL_VERSION}
        SOVERSION 0
    )
endif()

# The meta-types of the library's classes, for the QML module below, which
# registers them as foreign types, and for an app's own QML module that
# derives from them.
qt_extract_metatypes(PhosphorControl)

# Surface the CMake version to the C++ version() accessor so the two
# stay in sync (avoid drift between the project metadata + a hardcoded
# string literal in src/phosphorcontrol.cpp).
target_compile_definitions(PhosphorControl PRIVATE
    PHOSPHORCONTROL_VERSION_STR="${PHOSPHORCONTROL_VERSION}"
)

# ═══════════════════════════════════════════════════════════════════════════════
# PhosphorControlTest — ModuleTestHost, for a control module's own CI
#
# Test harness code (it stages a copy of the module and waits on event
# loops), so it is its own library rather than part of the runtime one,
# and it is not compiled into the QML module targets below.
# ═══════════════════════════════════════════════════════════════════════════════

add_library(PhosphorControlTest ${_phosphor_control_lib_type}
    include/PhosphorControl/ModuleTestHost.h
    src/moduletesthost.cpp
)
add_library(PhosphorControl::PhosphorControlTest ALIAS PhosphorControlTest)

generate_export_header(PhosphorControlTest
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/phosphorcontroltest_export.h
    EXPORT_MACRO_NAME PHOSPHORCONTROLTEST_EXPORT
)

target_link_libraries(PhosphorControlTest
    PUBLIC
        PhosphorControl::PhosphorControl
        Qt6::Core
)

set_target_properties(PhosphorControlTest PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
if(PHOSPHOR_CONTROL_BUILD_SHARED)
    set_target_properties(PhosphorControlTest PROPERTIES
        VERSION ${PHOSPHORCONTROL_VERSION}
        SOVERSION 0
    )
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# QML Module — org.phosphor.control (STATIC)
#
# The module registers the classes of the library above as foreign types
# (src/qml/phosphorcontrolforeign.h), so their code and their meta-objects
# exist once, in the library. A program, the QML engine and each control
# module plugin then share that one copy.
#
# This QML module is a STATIC archive. A program links
# `PhosphorControl::PhosphorControlQml` and its plugin
# `PhosphorControlQmlplugin`, in this tree or from an installed
# phosphor-libs: phosphor_install_static_qml_module below installs and
# exports both. A program that loads control module plugins loads the
# SHARED variant (PhosphorControlQmlShared, further down) from a QML
# import directory instead, and links no QML module of its own.
# ═══════════════════════════════════════════════════════════════════════════════

set(phosphorcontrol_qml_FILES
    qml/SettingsAppWindow.qml
    qml/Sidebar.qml
    qml/SidebarRow.qml
    qml/SidebarBackButton.qml
    qml/Breadcrumbs.qml
    qml/UnsavedChangesFooter.qml
    qml/PageHost.qml
    qml/PageLoadingIndicator.qml
    qml/DiscardChangesDialog.qml
    qml/AboutPageShell.qml
    qml/ExtensionSlot.qml
    qml/ExtensionFrame.qml
    qml/TabExtensionSlot.qml
    qml/ModulePage.qml
    # The settings page kit: the parts that the pages of a control module
    # build from. SettingsFlickable implements the revealAnchor() contract of
    # PageHost.
    qml/ColorButton.qml
    qml/ExpandChevron.qml
    qml/SettingsButtonGroup.qml
    qml/SettingsCard.qml
    qml/SettingsCheckList.qml
    qml/SettingsFlickable.qml
    qml/SettingsListEditor.qml
    qml/SettingsPathField.qml
    qml/SettingsReorderList.qml
    qml/SettingsRow.qml
    qml/SettingsSeparator.qml
    qml/SettingsShortcutField.qml
    qml/SettingsSlider.qml
    qml/SettingsSpinBox.qml
    qml/SettingsSwitch.qml
    qml/SettingsTextField.qml
    qml/SettingsTimeField.qml
    qml/WideComboBox.qml
)

# JS helpers shared by the QML chrome, which imports them by relative
# path. Listed apart from QML_FILES and shipped as plain resources of the
# module.
set(phosphorcontrol_qml_RESOURCES
    qml/LoaderHelpers.js
    qml/PathHelpers.js
    qml/SearchAnchorHelpers.js
)

# The foreign types, the only C++ of the module.
set(phosphorcontrol_qml_SOURCES
    src/qml/phosphorcontrolforeign.h
)

qt_add_qml_module(PhosphorControlQml
    URI org.phosphor.control
    VERSION 1.0
    STATIC
    RESOURCE_PREFIX /qt/qml
    SOURCES ${phosphorcontrol_qml_SOURCES}
    QML_FILES ${phosphorcontrol_qml_FILES}
    RESOURCES ${phosphorcontrol_qml_RESOURCES}
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/org/phosphor/control
)

add_library(PhosphorControl::PhosphorControlQml ALIAS PhosphorControlQml)

target_include_directories(PhosphorControlQml
    PRIVATE
        # The generated type registration guards each type with
        # `#if __has_include(<phosphorcontrolforeign.h>)`, using the bare name.
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/qml>
)

target_compile_features(PhosphorControlQml PUBLIC cxx_std_23)

target_link_libraries(PhosphorControlQml
    PUBLIC
        PhosphorControl::PhosphorControl
        # The QML files import org.phosphor.animation for the motion
        # profiles that they bind.
        # Linking the QML plugin here pulls phosphor-animation into
        # the consumer's QML import path automatically.
        PhosphorAnimation::PhosphorAnimationQml
        Qt6::Core
        Qt6::DBus
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
)

# Static archive: VERSION/SOVERSION apply to SHARED libraries only and are
# silently ignored on STATIC. Don't set them on PhosphorControlQml so the
# property surface matches what the target actually carries (mirrors
# phosphor-popout / phosphor-theme). The SHARED variant below keeps its own.

# ═══════════════════════════════════════════════════════════════════════════════
# QML Module — SHARED
# ═══════════════════════════════════════════════════════════════════════════════
#
# The same module as a plugin that a program loads from a QML import
# directory, without linking it: a program that loads control module plugins
# (they import the module by URI and link none), or a program that links an
# installed phosphor-libs without the STATIC module. phosphor_install_qml_module
# installs it in Qt's QML directory, or, embedded, in the app's own import
# directory when the app names it. The chrome imports org.phosphor.animation,
# which the engine loads from the import path as well.

option(PHOSPHOR_CONTROL_QML_INSTALL
    "Also build a SHARED variant of org.phosphor.control and install it"
    ON)

if(PHOSPHOR_CONTROL_QML_INSTALL)
    qt_add_qml_module(PhosphorControlQmlShared
        URI org.phosphor.control
        VERSION 1.0
        SHARED
        RESOURCE_PREFIX /qt/qml
        SOURCES ${phosphorcontrol_qml_SOURCES}
        QML_FILES ${phosphorcontrol_qml_FILES}
        RESOURCES ${phosphorcontrol_qml_RESOURCES}
        OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml_install/org/phosphor/control
    )

    target_include_directories(PhosphorControlQmlShared
        PRIVATE
            # Same bare-name `__has_include` as the STATIC module above.
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/qml>
    )

    target_link_libraries(PhosphorControlQmlShared
        PUBLIC
            PhosphorControl::PhosphorControl
            Qt6::Qml
            Qt6::Quick
    )

    set_target_properties(PhosphorControlQmlShared PROPERTIES
        VERSION ${PHOSPHORCONTROL_VERSION}
        SOVERSION 0
    )
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# Control module build support
# ═══════════════════════════════════════════════════════════════════════════════
#
# phosphor-control-metadata generates a module's translated metadata, anchor
# list and lupdate strings, and validates the metadata at build time.
# phosphor_add_control_module_metadata() drives it, and a module built out of
# tree gets both from find_package(PhosphorControl). Defined ahead of the
# examples and tests, so either can build a module.
#
# The tool compiles the library's metadata parser, modulemetadata.cpp,
# rather than linking the library, so it runs on QtCore alone. A rebuilt
# parser rebuilds the tool, which reruns every module's generation; linking
# the shared library would not have, since a build that sets
# LINK_DEPENDS_NO_SHARED (KDECMakeSettings does) does not relink an
# executable when only a library it links changed. The tool also needs no
# rpath to the library in the build tree or after install.
add_executable(phosphor-control-metadata
    tools/phosphor-control-metadata/main.cpp
    src/modulemetadata.cpp
)
add_executable(PhosphorControl::phosphor-control-metadata ALIAS phosphor-control-metadata)
target_include_directories(phosphor-control-metadata PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    # phosphorcontrol_export.h
    ${CMAKE_CURRENT_BINARY_DIR}
)
target_compile_features(phosphor-control-metadata PRIVATE cxx_std_23)
target_link_libraries(phosphor-control-metadata PRIVATE Qt6::Core)
# Like the library, whose sources it shares: each file keeps its own
# anonymous namespace.
set_target_properties(phosphor-control-metadata PROPERTIES UNITY_BUILD OFF)
if(NOT COMMAND phosphor_install_targets)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/PhosphorSuite.cmake")
endif()
phosphor_install_devel(TARGETS phosphor-control-metadata
    EXPORT PhosphorControlTargets
    RUNTIME DESTINATION ${KDE_INSTALL_LIBEXECDIR}/phosphor
)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/PhosphorControlModule.cmake)
phosphor_install_devel(FILES cmake/PhosphorControlModule.cmake DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorControl)

# ═══════════════════════════════════════════════════════════════════════════════
# Install
# ═══════════════════════════════════════════════════════════════════════════════
#
# KDE_INSTALL_* variables are resolved at the top of this file via the
# hoisted include(GNUInstallDirs) block — no per-section fallback
# include needed here.

phosphor_install_targets(TARGETS PhosphorControl EXPORT PhosphorControlTargets)
# ModuleTestHost serves a control module's own tests, never an app at run time.
phosphor_install_devel(TARGETS PhosphorControlTest EXPORT PhosphorControlTargets
    RUNTIME DESTINATION ${KDE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${KDE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${KDE_INSTALL_LIBDIR})

phosphor_install_static_qml_module(PhosphorControlQml EXPORT PhosphorControlTargets)

phosphor_install_devel(EXPORT PhosphorControlTargets
    FILE PhosphorControlTargets.cmake
    NAMESPACE PhosphorControl::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorControl
)

include(CMakePackageConfigHelpers)
phosphor_static_qml_import_dir(PHOSPHOR_STATIC_QML_IMPORT_DIR)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorControlConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorControlConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorControl
    PATH_VARS PHOSPHOR_STATIC_QML_IMPORT_DIR
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorControlConfigVersion.cmake"
    VERSION ${PHOSPHORCONTROL_VERSION}
    # SameMinorVersion is the pre-1.0 compatibility contract: a
    # find_package(PhosphorControl 0.1) call accepts 0.1.x patch
    # releases only — bumping to 0.2 is treated as breaking because
    # we still expect API/ABI to churn freely under 1.0. Switch this
    # back to SameMajorVersion once we hit 1.0 (when the API is
    # stabilized and we promise within-major back-compat).
    COMPATIBILITY SameMinorVersion
)
phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorControlConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorControlConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorControl
)

phosphor_install_devel(DIRECTORY include/PhosphorControl/
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorControl
    FILES_MATCHING PATTERN "*.h"
)

phosphor_install_devel(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/phosphorcontrol_export.h
        ${CMAKE_CURRENT_BINARY_DIR}/phosphorcontroltest_export.h
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorControl
)

# QML module install (SHARED variant).
if(PHOSPHOR_CONTROL_QML_INSTALL)
    # The module's QML imports org.phosphor.animation: its compiler reads the
    # type information of the SHARED variant, which must exist first.
    if(TARGET PhosphorAnimationQmlShared)
        add_dependencies(PhosphorControlQmlShared PhosphorAnimationQmlShared)
    endif()
    phosphor_install_qml_module(PhosphorControlQmlShared)
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# Tests
# ═══════════════════════════════════════════════════════════════════════════════

# enable_testing() here too, like the sibling libraries: a parent project
# that vendors this one with BUILD_TESTING on but never calls it would
# otherwise build the tests and register none of them.
if(CMAKE_PROJECT_NAME STREQUAL "PhosphorControl" OR PHOSPHOR_LIBS_TESTS)
    enable_testing()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
        add_subdirectory(tests)
    endif()
endif()
