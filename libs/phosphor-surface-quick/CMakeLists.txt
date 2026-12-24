# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# PhosphorSurfaceQuick — the Qt Quick consumer of surface-shader packs.
#
# phosphor-surface is the pack subsystem (contract, metadata, registry,
# chain composition) and stays Core/Gui-only so the KWin effect can link it
# without Qt Quick. This library is the on-screen half for a Qt Quick scene:
#
#   * SurfaceShaderItem — a PhosphorRendering::ShaderEffect subclass that
#     renders one surface pack over one live item through the leaner surface
#     UBO (PhosphorSurfaceShaders::SurfaceUniformProfile).
#   * SurfaceDecoration.qml — the chain host: captures an anchor item, runs
#     one SurfaceShaderItem per resolved stage and draws the result over the
#     anchor's rect. Shipped as the QML module `org.phosphor.surface`, which
#     also registers SurfaceShaderItem.
#
# Consumers: an app's daemon (OSD and popup decorations), a settings app (live
# decoration preview), the phosphor-shell binary (ShellChrome) and the unit
# tests of an app that exercise the host and the item's bindings. The shell
# tier depending on this library rather than on an app tier is what keeps the
# layer graph acyclic.

# 3.20 floor: C++23 (`cxx_std_23` / `CMAKE_CXX_STANDARD 23`) and
# cmake_language(DEFER CALL ...) for the plugin rpath (>= 3.19). A lower floor
# would fail mid-configure with an unknown feature or command error instead of a
# clear minimum-version message.
cmake_minimum_required(VERSION 3.20)

set(PHOSPHORSURFACEQUICK_VERSION "0.1.0")

if(NOT PROJECT_VERSION)
    project(PhosphorSurfaceQuick VERSION ${PHOSPHORSURFACEQUICK_VERSION} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
endif()

include(GenerateExportHeader)

# ===============================================================================
# Dependencies
# ===============================================================================

# Pin to 6.11 to match phosphor-rendering, whose ShaderEffect this subclasses.
find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Qml Quick)
if(NOT TARGET Qt6::GuiPrivate)
    find_package(Qt6GuiPrivate CONFIG REQUIRED)
endif()

qt_policy(SET QTP0001 NEW)

# PhosphorRendering — SurfaceShaderItem derives from ShaderEffect and drives a
# stock ShaderNodeRhi.
if(NOT TARGET PhosphorRendering::PhosphorRendering)
    find_package(PhosphorRendering 0.1.0 REQUIRED)
endif()

# PhosphorSurface — the surface UBO profile the node is created with, and the
# entry-point scaffold the registry generates.
if(NOT TARGET PhosphorSurface::PhosphorSurface)
    find_package(PhosphorSurface 0.1.0 REQUIRED)
endif()

# PhosphorShaders — ShaderRegistry::wallpaperSliceNormalized for the backdrop
# placement.
if(NOT TARGET PhosphorShaders::PhosphorShaders)
    find_package(PhosphorShaders CONFIG REQUIRED)
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Suppress -Wmissing-include-dirs for the targets qt_add_qml_module generates
# below (qmltyperegistration, resource init, qmlplugin). Qt adds
# `<target>_autogen/include` to each sub-target's -I list; those sub-targets
# carry no Q_OBJECT, so AUTOMOC produces nothing and the directory is empty or,
# after `--clean-first`, missing, and cc1plus fires before AUTOMOC recreates
# it. DIRECTORY scope so every implicitly generated sub-target picks it up.
# Mirrors phosphor-animation and phosphor-control.
set_property(DIRECTORY APPEND PROPERTY COMPILE_OPTIONS "-Wno-missing-include-dirs")

# ===============================================================================
# Sources
# ===============================================================================

set(phosphorsurfacequick_public_HDRS
    include/PhosphorSurfaceQuick/SurfaceShaderItem.h
)

set(phosphorsurfacequick_SRCS
    src/surfaceshaderitem.cpp
)

set(phosphorsurfacequick_qml_FILES
    qml/SurfaceDecoration.qml
)

# ===============================================================================
# PhosphorSurfaceQuick Library
# ===============================================================================

add_library(PhosphorSurfaceQuick SHARED
    ${phosphorsurfacequick_public_HDRS}
    ${phosphorsurfacequick_SRCS}
)

add_library(PhosphorSurfaceQuick::PhosphorSurfaceQuick ALIAS PhosphorSurfaceQuick)

generate_export_header(PhosphorSurfaceQuick
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorSurfaceQuick/phosphorsurfacequick_export.h
    EXPORT_MACRO_NAME PHOSPHORSURFACEQUICK_EXPORT
)

if(NOT DEFINED KDE_INSTALL_INCLUDEDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_INCLUDEDIR ${CMAKE_INSTALL_INCLUDEDIR})
endif()

if(NOT DEFINED KDE_INSTALL_LIBDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_LIBDIR ${CMAKE_INSTALL_LIBDIR})
endif()

if(NOT DEFINED KDE_INSTALL_QMLDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_QMLDIR ${CMAKE_INSTALL_LIBDIR}/qt6/qml)
endif()

target_include_directories(PhosphorSurfaceQuick
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
)

target_compile_features(PhosphorSurfaceQuick PUBLIC cxx_std_23)

# Qt6::Qml and Qt6::Quick are PUBLIC because the public header derives from a
# Qt Quick item, whose API names QtQml types. PhosphorRendering and PhosphorSurface are PUBLIC
# because the header derives from ShaderEffect and names ShaderNodeRhi.
target_link_libraries(PhosphorSurfaceQuick
    PUBLIC
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        PhosphorRendering::PhosphorRendering
        PhosphorSurface::PhosphorSurface
    PRIVATE
        PhosphorShaders::PhosphorShaders
        # ShaderNodeRhi.h includes <rhi/qrhi.h>; the same private-header
        # dependency that the item had before it moved here.
        Qt6::GuiPrivate
)

set_target_properties(PhosphorSurfaceQuick PROPERTIES
    VERSION ${PHOSPHORSURFACEQUICK_VERSION}
    SOVERSION 0
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ===============================================================================
# QML Module — org.phosphor.surface (STATIC)
# ===============================================================================
#
# Registers the item of the library above as a foreign type
# (src/qml/surfaceshaderitemforeign.h), beside the QML host, so the item's code
# and meta-object exist once, in the library. Same three-target shape as
# phosphor-control: the C++ library for C++ consumers (the daemon's warm bake
# calls SurfaceShaderItem::surfaceIncludePaths), this STATIC module for
# programs that link it, and a SHARED variant below for a program that loads
# the module from a QML import directory.
#
# The STATIC module and its plugin are installed and exported too
# (phosphor_install_static_qml_module below), for a program that links an
# installed phosphor-libs.

# The meta-types of the item, for the foreign registration.
qt_extract_metatypes(PhosphorSurfaceQuick)

set(phosphorsurfacequick_qml_SOURCES
    src/qml/surfaceshaderitemforeign.h
)

qt_add_qml_module(PhosphorSurfaceQuickQml
    URI org.phosphor.surface
    VERSION 1.0
    STATIC
    RESOURCE_PREFIX /qt/qml
    SOURCES ${phosphorsurfacequick_qml_SOURCES}
    QML_FILES ${phosphorsurfacequick_qml_FILES}
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/org/phosphor/surface
)

add_library(PhosphorSurfaceQuick::PhosphorSurfaceQuickQml ALIAS PhosphorSurfaceQuickQml)

target_include_directories(PhosphorSurfaceQuickQml
    PRIVATE
        # The generated type registration guards each type with
        # `#if __has_include(<surfaceshaderitemforeign.h>)`, using the bare name.
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/qml>
)

target_compile_features(PhosphorSurfaceQuickQml PUBLIC cxx_std_23)

target_link_libraries(PhosphorSurfaceQuickQml
    PUBLIC
        PhosphorSurfaceQuick::PhosphorSurfaceQuick
        Qt6::Qml
        Qt6::Quick
)

# ===============================================================================
# QML Module — SHARED
# ===============================================================================
#
# The same module as a plugin that a program loads from a QML import directory,
# without linking it: a program that loads plugins which import the module by
# URI, or an out-of-tree QML consumer of the installed QML path (it also gives
# qmllint and qmlls the types of the module). phosphor_install_qml_module
# installs it in Qt's QML directory, or, embedded, in the app's own import
# directory when the app names it.

option(PHOSPHOR_SURFACE_QUICK_QML_INSTALL
    "Also build a SHARED variant of org.phosphor.surface and install it"
    ON)

if(PHOSPHOR_SURFACE_QUICK_QML_INSTALL)
    qt_add_qml_module(PhosphorSurfaceQuickQmlShared
        URI org.phosphor.surface
        VERSION 1.0
        SHARED
        RESOURCE_PREFIX /qt/qml
        SOURCES ${phosphorsurfacequick_qml_SOURCES}
        QML_FILES ${phosphorsurfacequick_qml_FILES}
        OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml_install/org/phosphor/surface
    )

    target_include_directories(PhosphorSurfaceQuickQmlShared
        PRIVATE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/qml>
    )

    target_link_libraries(PhosphorSurfaceQuickQmlShared
        PUBLIC
            PhosphorSurfaceQuick::PhosphorSurfaceQuick
            Qt6::Qml
            Qt6::Quick
    )

    set_target_properties(PhosphorSurfaceQuickQmlShared PROPERTIES
        VERSION ${PHOSPHORSURFACEQUICK_VERSION}
        SOVERSION 0
    )
endif()

# ===============================================================================
# Tests
# ===============================================================================

if(CMAKE_PROJECT_NAME STREQUAL "PhosphorSurfaceQuick" OR PHOSPHOR_LIBS_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ===============================================================================
# Install
# ===============================================================================

if(NOT DEFINED KDE_INSTALL_BINDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_BINDIR ${CMAKE_INSTALL_BINDIR})
endif()

if(NOT COMMAND phosphor_install_targets)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/PhosphorSuite.cmake")
endif()
phosphor_install_targets(TARGETS PhosphorSurfaceQuick EXPORT PhosphorSurfaceQuickTargets)

phosphor_install_devel(FILES ${phosphorsurfacequick_public_HDRS}
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorSurfaceQuick
)
phosphor_install_devel(FILES ${CMAKE_CURRENT_BINARY_DIR}/PhosphorSurfaceQuick/phosphorsurfacequick_export.h
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorSurfaceQuick
)

phosphor_install_static_qml_module(PhosphorSurfaceQuickQml EXPORT PhosphorSurfaceQuickTargets)

phosphor_install_devel(EXPORT PhosphorSurfaceQuickTargets
    FILE PhosphorSurfaceQuickTargets.cmake
    NAMESPACE PhosphorSurfaceQuick::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorSurfaceQuick
)

include(CMakePackageConfigHelpers)
phosphor_static_qml_import_dir(PHOSPHOR_STATIC_QML_IMPORT_DIR)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorSurfaceQuickConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorSurfaceQuickConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorSurfaceQuick
    PATH_VARS PHOSPHOR_STATIC_QML_IMPORT_DIR
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorSurfaceQuickConfigVersion.cmake"
    VERSION ${PHOSPHORSURFACEQUICK_VERSION}
    COMPATIBILITY SameMajorVersion
)
phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorSurfaceQuickConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorSurfaceQuickConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorSurfaceQuick
)

if(PHOSPHOR_SURFACE_QUICK_QML_INSTALL)
    phosphor_install_qml_module(PhosphorSurfaceQuickQmlShared)
endif()
