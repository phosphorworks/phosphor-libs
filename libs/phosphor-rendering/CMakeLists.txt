# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# PhosphorRendering — GPU-accelerated shader rendering via Qt RHI
#
# Two targets:
#   * PhosphorRenderingCore (PhosphorRendering::Core): Quick-free core with
#     ShaderPass and ShaderCompiler. Links Qt6::Core, Qt6::Gui,
#     PhosphorShaders::PhosphorShaders (plus private Qt6::GuiPrivate and
#     Qt6::ShaderToolsPrivate).
#   * PhosphorRendering (PhosphorRendering::PhosphorRendering): Qt Quick
#     integration (ShaderNodeRhi, ShaderEffect, ZoneShaderNodeRhi). Built when
#     PHOSPHOR_RENDERING_QUICK is ON.

cmake_minimum_required(VERSION 3.20)

set(PHOSPHORRENDERING_VERSION "0.1.0")

if(DEFINED QT_MIN_VERSION)
    set(PHOSPHORRENDERING_QT_MIN ${QT_MIN_VERSION})
else()
    set(PHOSPHORRENDERING_QT_MIN "6.11.0")
endif()

if(NOT PROJECT_VERSION)
    project(PhosphorRendering VERSION ${PHOSPHORRENDERING_VERSION} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
endif()

option(PHOSPHOR_RENDERING_QUICK "Build the Qt Quick rendering integration (ShaderNodeRhi, ShaderEffect, ZoneShaderNodeRhi)" ON)

include(GenerateExportHeader)
include(CMakePackageConfigHelpers)

# ═══════════════════════════════════════════════════════════════════════════════
# Dependencies (Core: no Qt Quick, no Qt Svg)
# ═══════════════════════════════════════════════════════════════════════════════

find_package(Qt6 ${PHOSPHORRENDERING_QT_MIN} REQUIRED COMPONENTS Core Gui ShaderTools)
if(NOT TARGET Qt6::GuiPrivate)
    find_package(Qt6GuiPrivate CONFIG REQUIRED)
endif()
if(NOT TARGET Qt6::ShaderToolsPrivate)
    find_package(Qt6ShaderToolsPrivate CONFIG REQUIRED)
endif()

if(NOT TARGET PhosphorShaders::PhosphorShaders)
    find_package(PhosphorShaders CONFIG REQUIRED)
endif()

if(NOT DEFINED KDE_INSTALL_INCLUDEDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_INCLUDEDIR ${CMAKE_INSTALL_INCLUDEDIR})
endif()
if(NOT DEFINED KDE_INSTALL_LIBDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_LIBDIR ${CMAKE_INSTALL_LIBDIR})
endif()
if(NOT DEFINED KDE_INSTALL_BINDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_BINDIR ${CMAKE_INSTALL_BINDIR})
endif()

if(NOT COMMAND phosphor_install_targets)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/PhosphorSuite.cmake")
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# PhosphorRenderingCore (Quick-free QRhi shader pass + compiler)
# ═══════════════════════════════════════════════════════════════════════════════

set(phosphorrendering_core_SRCS
    src/shadercompiler.cpp
    src/shaderpass_core.cpp
    src/shaderpass_pipeline.cpp
    src/shaderpass_uniforms.cpp
    src/shaderpass_setters.cpp
)

set(phosphorrendering_core_public_HDRS
    include/PhosphorRendering/ShaderCompiler.h
    include/PhosphorRendering/ShaderPass.h
)

add_library(PhosphorRenderingCore SHARED
    ${phosphorrendering_core_public_HDRS}
    ${phosphorrendering_core_SRCS}
)

add_library(PhosphorRendering::Core ALIAS PhosphorRenderingCore)

generate_export_header(PhosphorRenderingCore
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorRendering/phosphorrenderingcore_export.h
    EXPORT_MACRO_NAME PHOSPHORRENDERINGCORE_EXPORT
)

target_include_directories(PhosphorRenderingCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(PhosphorRenderingCore PUBLIC cxx_std_23)

target_link_libraries(PhosphorRenderingCore
    PUBLIC
        Qt6::Core
        Qt6::Gui
        PhosphorShaders::PhosphorShaders
    PRIVATE
        Qt6::GuiPrivate
        Qt6::ShaderToolsPrivate
)

set_target_properties(PhosphorRenderingCore PROPERTIES
    EXPORT_NAME Core
    VERSION ${PHOSPHORRENDERING_VERSION}
    SOVERSION 0
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    UNITY_BUILD OFF
)

phosphor_install_targets(TARGETS PhosphorRenderingCore EXPORT PhosphorRenderingCoreTargets)

phosphor_install_devel(FILES
    ${phosphorrendering_core_public_HDRS}
    include/PhosphorRendering/ShaderCompiler
    include/PhosphorRendering/ShaderPass
    ${CMAKE_CURRENT_BINARY_DIR}/PhosphorRendering/phosphorrenderingcore_export.h
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorRendering
)

phosphor_install_devel(EXPORT PhosphorRenderingCoreTargets
    FILE PhosphorRenderingCoreTargets.cmake
    NAMESPACE PhosphorRendering::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorRenderingCore
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorRenderingCoreConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingCoreConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorRenderingCore
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingCoreConfigVersion.cmake"
    VERSION ${PHOSPHORRENDERING_VERSION}
    COMPATIBILITY SameMajorVersion
)

phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingCoreConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingCoreConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorRenderingCore
)

# ═══════════════════════════════════════════════════════════════════════════════
# PhosphorRendering (Qt Quick integration)
# ═══════════════════════════════════════════════════════════════════════════════

if(PHOSPHOR_RENDERING_QUICK)
    find_package(Qt6 ${PHOSPHORRENDERING_QT_MIN} REQUIRED COMPONENTS Quick Svg)

    set(phosphorrendering_SRCS
        src/shadernoderhi.cpp
        src/shadereffect.cpp
        src/shadereffect_params.cpp
        src/shadereffect_setters.cpp
        src/zonelabeltexture.cpp
        src/zoneshadernoderhi.cpp
    )

    set(phosphorrendering_public_HDRS
        include/PhosphorRendering/PhosphorRendering.h
        include/PhosphorRendering/ShaderNodeLiveness.h
        include/PhosphorRendering/ShaderNodeRhi.h
        include/PhosphorRendering/ShaderEffect.h
        include/PhosphorRendering/ZoneShaderCommon.h
        include/PhosphorRendering/ZoneUniformExtension.h
        include/PhosphorRendering/ZoneLabelTexture.h
        include/PhosphorRendering/ZoneShaderNodeRhi.h
    )

    add_library(PhosphorRendering SHARED
        ${phosphorrendering_public_HDRS}
        ${phosphorrendering_SRCS}
    )

    add_library(PhosphorRendering::PhosphorRendering ALIAS PhosphorRendering)

    generate_export_header(PhosphorRendering
        EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorRendering/phosphorrendering_export.h
        EXPORT_MACRO_NAME PHOSPHORRENDERING_EXPORT
    )

    target_include_directories(PhosphorRendering
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
            $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_compile_features(PhosphorRendering PUBLIC cxx_std_23)

    target_link_libraries(PhosphorRendering
        PUBLIC
            Qt6::Core
            Qt6::Gui
            Qt6::Quick
            PhosphorShaders::PhosphorShaders
            PhosphorRendering::Core
        PRIVATE
            Qt6::GuiPrivate
            Qt6::Svg
    )

    set_target_properties(PhosphorRendering PROPERTIES
        VERSION ${PHOSPHORRENDERING_VERSION}
        SOVERSION 0
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        UNITY_BUILD OFF
    )

    phosphor_install_targets(TARGETS PhosphorRendering EXPORT PhosphorRenderingTargets)

    phosphor_install_devel(FILES
        ${phosphorrendering_public_HDRS}
        include/PhosphorRendering/ShaderNodeRhi
        include/PhosphorRendering/ShaderEffect
        ${CMAKE_CURRENT_BINARY_DIR}/PhosphorRendering/phosphorrendering_export.h
        DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorRendering
    )

    phosphor_install_devel(EXPORT PhosphorRenderingTargets
        FILE PhosphorRenderingTargets.cmake
        NAMESPACE PhosphorRendering::
        DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorRendering
    )

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorRenderingConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingConfig.cmake"
        INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorRendering
    )

    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingConfigVersion.cmake"
        VERSION ${PHOSPHORRENDERING_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    phosphor_install_devel(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/PhosphorRenderingConfigVersion.cmake"
        DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorRendering
    )
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# Tests
# ═══════════════════════════════════════════════════════════════════════════════

if(CMAKE_PROJECT_NAME STREQUAL "PhosphorRendering" OR PHOSPHOR_LIBS_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
