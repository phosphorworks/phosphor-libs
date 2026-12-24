# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# PhosphorAnimation — unified animation library for Phosphor-based shells.
#
# A Qt6/C++23 library providing the building blocks for shell/compositor
# animation systems:
#
#   * Polymorphic Curve base with concrete Easing (cubic-bezier + elastic
#     + bounce) and Spring (angular-frequency + damping-ratio) subclasses.
#   * CurveRegistry for string-id <-> factory, enabling config round-trip
#     and third-party curve extension.
#   * Profile + hierarchical ProfileTree with walk-up inheritance.
#   * IMotionClock abstraction + AnimatedValue<T> template with
#     MotionSpec<T> runtime bundle and RetargetPolicy.
#   * SnapPolicy gate for animation-start threshold filtering.
#   * QML module (org.phosphor.animation): PhosphorMotionAnimation (a
#     PropertyAnimation bound to PhosphorMotionResolver), PhosphorCurve, PhosphorEasing, PhosphorSpring, PhosphorProfile,
#     QtQuickClockManager.
#   * Shader-backed animation pipeline: AnimationShaderContract,
#     AnimationShaderEffect, AnimationShaderRegistry, ShaderProfile,
#     ShaderProfileTree.
#   * SurfaceAnimator: ISurfaceAnimator bridging phosphor-layer surfaces
#     to the motion runtime.

cmake_minimum_required(VERSION 3.20)

set(PHOSPHORANIMATION_VERSION "0.2.0")

# The Qt floor this library requires AND advertises in its generated
# PhosphorAnimationConfig.cmake. Taken from the top-level QT_MIN_VERSION when built in-tree
# so the two can never drift, with its own value for a STANDALONE build, where
# that variable does not exist. The fallback is not optional: the Config template
# substitutes this, and an undefined variable expands to nothing and ships a
# config whose find_dependency(Qt6 ...) carries no version floor at all. Same
# shape as phosphor-rendering.
if(DEFINED QT_MIN_VERSION)
    set(PHOSPHORANIMATION_QT_MIN ${QT_MIN_VERSION})
else()
    set(PHOSPHORANIMATION_QT_MIN "6.11.0")
endif()

if(NOT PROJECT_VERSION)
    project(PhosphorAnimation VERSION ${PHOSPHORANIMATION_VERSION} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
endif()

include(GenerateExportHeader)

# ===============================================================================
# Dependencies
# ===============================================================================

# Pin to 6.11 to match sibling phosphor-* libraries.
find_package(Qt6 ${PHOSPHORANIMATION_QT_MIN} REQUIRED COMPONENTS Core Gui Quick Qml)

# contract_pins.cpp includes <rhi/qrhi.h> through ShaderNodeRhi.h.
if(NOT TARGET Qt6::GuiPrivate)
    find_package(Qt6GuiPrivate CONFIG REQUIRED)
endif()

# phosphor-fsloader -- filesystem-backed loader scaffolding.
if(NOT TARGET PhosphorFsLoader::PhosphorFsLoader)
    find_package(PhosphorFsLoader 0.1.0 REQUIRED)
endif()

# <PhosphorShaders/CustomParamsKey.h>, and drawLegSeed() of <PhosphorShaders/BaseUniforms.h>.
if(NOT TARGET PhosphorShaders::PhosphorShaders)
    find_package(PhosphorShaders CONFIG REQUIRED)
endif()

# PhosphorRegistry — AnimationShaderRegistry composes Registry<AnimationPack>
# + MetadataPackLoader<AnimationPack> (publicly exposed via its header).
if(NOT TARGET PhosphorRegistry::PhosphorRegistry)
    find_package(PhosphorRegistry 0.1.0 REQUIRED)
endif()

# phosphor-layer -- Surface lifecycle (ISurfaceAnimator base).
if(NOT TARGET PhosphorLayer::PhosphorLayer)
    find_package(PhosphorLayer CONFIG REQUIRED)
endif()

# phosphor-rendering -- ShaderEffect used by SurfaceAnimator.
if(NOT TARGET PhosphorRendering::PhosphorRendering)
    find_package(PhosphorRendering CONFIG REQUIRED)
endif()

# Optional Qt Quick support -- builds QtQuickClock for QML-side
# animation drivers. Off by default so headless consumers skip Qt Quick.
option(PHOSPHOR_ANIMATION_QUICK "Build QtQuickClock (requires Qt6::Quick)" OFF)

# Resource-prefix policy. NEW = use `:/qt/qml/` as the QML module resource
# prefix.
qt_policy(SET QTP0001 NEW)

# Position-independent code is required for Qt's QML type-registration
# sub-targets.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Suppress -Wmissing-include-dirs for Qt-managed AUTOMOC scratch dirs.
set_property(DIRECTORY APPEND PROPERTY COMPILE_OPTIONS "-Wno-missing-include-dirs")

# ===============================================================================
# Public headers
# ===============================================================================

set(phosphoranimation_core_public_HDRS
    include/PhosphorAnimation/AnimationLimits.h
    include/PhosphorAnimation/PhosphorAnimation.h
    include/PhosphorAnimation/Curve.h
    include/PhosphorAnimation/Easing.h
    include/PhosphorAnimation/Spring.h
    include/PhosphorAnimation/CurveRegistry.h
    include/PhosphorAnimation/IMotionClock.h
    include/PhosphorAnimation/RetargetPolicy.h
    include/PhosphorAnimation/MotionSpec.h
    include/PhosphorAnimation/Interpolate.h
    include/PhosphorAnimation/AnimatedValue.h
    include/PhosphorAnimation/AnimatedValue_geometric.h
    include/PhosphorAnimation/AnimatedValue_lifecycle_extras.h
    include/PhosphorAnimation/AnimationController.h
    include/PhosphorAnimation/Profile.h
    include/PhosphorAnimation/ProfilePaths.h
    include/PhosphorAnimation/ProfileTree.h
    include/PhosphorAnimation/SnapPolicy.h
    include/PhosphorAnimation/StaggerTimer.h
    include/PhosphorAnimation/StripMotionSampler.h
    include/PhosphorAnimation/PhosphorProfileRegistry.h
    include/PhosphorAnimation/CurveLoader.h
    include/PhosphorAnimation/ProfileLoader.h
)

set(phosphoranimation_shaders_public_HDRS
    # Quick-free shader pipeline (ex phosphor-animation-shaders)
    include/PhosphorAnimation/PhosphorAnimationShaders.h
    include/PhosphorAnimation/AnimationShaderContract.h
    include/PhosphorAnimation/AnimationShaderEffect.h
    include/PhosphorAnimation/AnimationShaderRegistry.h
    include/PhosphorAnimation/AnimationUniformExtension.h
    include/PhosphorAnimation/ShaderProfile.h
    include/PhosphorAnimation/ShaderProfileTree.h
)

set(phosphoranimation_public_HDRS
    include/PhosphorAnimation/AnimationShaderItemConfig.h

    # Layer animator (ex phosphor-animation-layer)
    include/PhosphorAnimation/PhosphorAnimationLayer.h
    include/PhosphorAnimation/SurfaceAnimator.h
)

# QML wrapper headers — installed alongside the public headers but
# NOT compiled into the main PhosphorAnimation target, because their
# implementations (phosphorcurve.cpp, phosphormotionresolver.cpp,
# qtquickclockmanager.cpp) only live in PhosphorAnimationQml. Listing
# them in the main target's source set caused AUTOMOC to generate
# moc references against absent implementations, producing the
# "undefined reference to ~PhosphorMotionResolver()" link errors
# after the QML SRCS were extracted to the QML target.
set(phosphoranimation_qml_HDRS
    include/PhosphorAnimation/PhosphorEasing.h
    include/PhosphorAnimation/PhosphorSpring.h
    include/PhosphorAnimation/PhosphorCurve.h
    include/PhosphorAnimation/PhosphorProfile.h
    include/PhosphorAnimation/QtQuickClockManager.h
    include/PhosphorAnimation/PhosphorMotionResolver.h
)

# ===============================================================================
# Sources
# ===============================================================================

set(phosphoranimation_core_SRCS
    src/curve.cpp
    src/easing.cpp
    src/spring.cpp
    src/curveregistry.cpp
    src/profile.cpp
    src/profilepaths.cpp
    src/profiletree.cpp
    src/imotionclock.cpp
    src/animatedvalue.cpp
    src/snappolicy.cpp
    src/staggertimer.cpp
    src/phosphorprofileregistry.cpp
    src/curveloader.cpp
    src/profileloader.cpp
)

set(phosphoranimation_shaders_SRCS
    # Quick-free shader pipeline (ex phosphor-animation-shaders)
    src/animationshadereffect.cpp
    src/animationshaderregistry.cpp
    src/shaderprofile.cpp
    src/shaderprofiletree.cpp
)

set(phosphoranimation_SRCS
    src/contract_pins.cpp

    # Layer animator (ex phosphor-animation-layer)
    src/surfaceanimator.cpp
    src/surfaceanimator_shaderattach.cpp
    src/surfaceanimator_tracks.cpp
    src/surfaceanimator_tick.cpp
    src/surfaceanimator_quick.cpp
)

# ===============================================================================
# QML module sources (shared between STATIC and SHARED modules)
# ===============================================================================

set(_phosphor_animation_qml_sources
    src/phosphoranimation_qml_plugin.cpp
    src/phosphorcurve.cpp
    src/qtquickclockmanager.cpp
    src/phosphormotionresolver.cpp
    include/PhosphorAnimation/PhosphorEasing.h
    include/PhosphorAnimation/PhosphorSpring.h
    include/PhosphorAnimation/PhosphorCurve.h
    include/PhosphorAnimation/PhosphorProfile.h
    include/PhosphorAnimation/QtQuickClockManager.h
    include/PhosphorAnimation/PhosphorMotionResolver.h
)

# PhosphorMotionAnimation: a PropertyAnimation bound to PhosphorMotionResolver.
# The alias puts it at the root of the module, beside the qmldir. A QML file in
# a subdirectory gets that directory as its implicit import, and there the C++
# type PhosphorMotionResolver of this module is not a type.
set(_phosphor_animation_qml_files
    qml/PhosphorMotionAnimation.qml
)
set_source_files_properties(qml/PhosphorMotionAnimation.qml
    PROPERTIES QT_RESOURCE_ALIAS PhosphorMotionAnimation.qml)

# ===============================================================================
# PhosphorAnimationCore Library (motion runtime without Qt Quick / Qml / Layer)
# ===============================================================================

if(NOT COMMAND phosphor_install_targets)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/PhosphorSuite.cmake")
endif()

if(NOT DEFINED KDE_INSTALL_INCLUDEDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_INCLUDEDIR ${CMAKE_INSTALL_INCLUDEDIR})
endif()

if(NOT DEFINED KDE_INSTALL_LIBDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_LIBDIR ${CMAKE_INSTALL_LIBDIR})
endif()

if(NOT DEFINED CMAKE_INSTALL_FULL_DATADIR)
    include(GNUInstallDirs)
endif()

if(NOT DEFINED KDE_INSTALL_QMLDIR)
    include(GNUInstallDirs)
    set(KDE_INSTALL_QMLDIR ${CMAKE_INSTALL_LIBDIR}/qt6/qml)
endif()

add_library(PhosphorAnimationCore SHARED
    ${phosphoranimation_core_public_HDRS}
    ${phosphoranimation_core_SRCS}
)

add_library(PhosphorAnimation::Core ALIAS PhosphorAnimationCore)

qt6_add_resources(PhosphorAnimationCore "phosphoranimation_core_schemas"
    PREFIX "/phosphoranimation/schemas"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/../../data/schemas"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/../../data/schemas/curve.schema.json"
)

generate_export_header(PhosphorAnimationCore
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimation/phosphoranimationcore_export.h
    EXPORT_MACRO_NAME PHOSPHORANIMATIONCORE_EXPORT
)

target_include_directories(PhosphorAnimationCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
)

target_compile_definitions(PhosphorAnimationCore PRIVATE
    "PHOSPHORANIMATION_INSTALL_DATADIR=\"${CMAKE_INSTALL_FULL_DATADIR}/phosphor-animation\""
)

target_compile_features(PhosphorAnimationCore PUBLIC cxx_std_23)

target_link_libraries(PhosphorAnimationCore
    PUBLIC
        Qt6::Core
        Qt6::Gui
        PhosphorRegistry::PhosphorRegistry
        PhosphorFsLoader::PhosphorFsLoader
)

set_target_properties(PhosphorAnimationCore PROPERTIES
    EXPORT_NAME Core
    VERSION ${PHOSPHORANIMATION_VERSION}
    SOVERSION 0
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ===============================================================================
# PhosphorAnimationShaders Library (Quick-free shader packs, profiles, UBO tail)
# ===============================================================================

add_library(PhosphorAnimationShaders SHARED
    ${phosphoranimation_shaders_public_HDRS}
    ${phosphoranimation_shaders_SRCS}
)

add_library(PhosphorAnimation::Shaders ALIAS PhosphorAnimationShaders)

# Embed the animation-metadata JSON Schema so AnimationShaderRegistry can
# validate on load without an installed data path.
qt6_add_resources(PhosphorAnimationShaders "phosphoranimation_shader_schemas"
    PREFIX "/phosphoranimation/schemas"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/../../data/schemas"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/../../data/schemas/animation-metadata.schema.json"
)

generate_export_header(PhosphorAnimationShaders
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimation/phosphoranimationshaders_export.h
    EXPORT_MACRO_NAME PHOSPHORANIMATIONSHADERS_EXPORT
)

target_include_directories(PhosphorAnimationShaders
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
)

target_compile_features(PhosphorAnimationShaders PUBLIC cxx_std_23)

target_link_libraries(PhosphorAnimationShaders
    PUBLIC
        Qt6::Core
        Qt6::Gui
        PhosphorAnimation::Core
        PhosphorRegistry::PhosphorRegistry
        PhosphorFsLoader::PhosphorFsLoader
        PhosphorShaders::PhosphorShaders
)

set_target_properties(PhosphorAnimationShaders PROPERTIES
    EXPORT_NAME Shaders
    VERSION ${PHOSPHORANIMATION_VERSION}
    SOVERSION 0
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ===============================================================================
# PhosphorAnimation Library (layer animator + Qt Quick umbrella)
# ===============================================================================

add_library(PhosphorAnimation SHARED
    ${phosphoranimation_public_HDRS}
    ${phosphoranimation_SRCS}
)

add_library(PhosphorAnimation::PhosphorAnimation ALIAS PhosphorAnimation)

generate_export_header(PhosphorAnimation
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimation/phosphoranimation_export.h
    EXPORT_MACRO_NAME PHOSPHORANIMATION_EXPORT
)

target_include_directories(PhosphorAnimation
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
)

target_compile_features(PhosphorAnimation PUBLIC cxx_std_23)

# Qt6::GuiPrivate is PRIVATE: contract_pins.cpp includes ShaderNodeRhi.h, which
# includes <rhi/qrhi.h>, and Qt ships the rhi/ headers only as private headers.
target_link_libraries(PhosphorAnimation
    PUBLIC
        PhosphorAnimation::Core
        PhosphorAnimation::Shaders
        Qt6::Quick
        Qt6::Qml
        PhosphorShaders::PhosphorShaders
        PhosphorLayer::PhosphorLayer
        PhosphorRendering::PhosphorRendering
    PRIVATE
        Qt6::GuiPrivate
)

# Gate QtQuickClock behind the opt-in flag.
if(PHOSPHOR_ANIMATION_QUICK)
    target_sources(PhosphorAnimation PRIVATE
        src/qtquickclock.cpp
        include/PhosphorAnimation/QtQuickClock.h
    )
    phosphor_install_devel(FILES include/PhosphorAnimation/QtQuickClock.h
            DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorAnimation)
endif()

set_target_properties(PhosphorAnimation PROPERTIES
    VERSION ${PHOSPHORANIMATION_VERSION}
    SOVERSION 0
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ===============================================================================
# QML Module — STATIC
# ===============================================================================
#
# Every app links this module. It is installed and exported too, with its
# plugin (phosphor_install_static_qml_module below), so a program that links an
# installed phosphor-libs links the same static plugin.

qt_add_qml_module(PhosphorAnimationQml
    URI org.phosphor.animation
    VERSION 1.0
    STATIC
    SOURCES ${_phosphor_animation_qml_sources}
    QML_FILES ${_phosphor_animation_qml_files}
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/org/phosphor/animation
)

# Namespace alias for in-tree consumers.
add_library(PhosphorAnimation::PhosphorAnimationQml ALIAS PhosphorAnimationQml)

target_include_directories(PhosphorAnimationQml
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
    PRIVATE
        # The generated <module>_qmltyperegistrations.cpp guards each registered
        # type with `#if __has_include(<PhosphorCurve.h>)` using the BARE header
        # name, so the header's own directory must be on the include path for the
        # registration to resolve it. A non-unity build compiles that generated
        # TU alone (no batch-mate to declare the type), so without this it fails
        # with "PhosphorAnimation … not declared". PRIVATE — consumers still use
        # the <PhosphorAnimation/…> spelling via the PUBLIC include dir above.
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/PhosphorAnimation>
)

target_compile_features(PhosphorAnimationQml PUBLIC cxx_std_23)

target_link_libraries(PhosphorAnimationQml
    PUBLIC
        PhosphorAnimation::PhosphorAnimation
        Qt6::Core
        Qt6::Gui
        Qt6::Quick
        Qt6::Qml
)

set_target_properties(PhosphorAnimationQml PROPERTIES
    VERSION ${PHOSPHORANIMATION_VERSION}
    SOVERSION 0
)

# ===============================================================================
# QML Module — SHARED (install-only runtime plugin)
# ===============================================================================

option(PHOSPHOR_ANIMATION_QML_INSTALL
    "Also build a SHARED variant of org.phosphor.animation and install it"
    ON)

if(PHOSPHOR_ANIMATION_QML_INSTALL)
    qt_add_qml_module(PhosphorAnimationQmlShared
        URI org.phosphor.animation
        VERSION 1.0
        SHARED
        SOURCES ${_phosphor_animation_qml_sources}
        QML_FILES ${_phosphor_animation_qml_files}
        OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml_install/org/phosphor/animation
    )

    target_include_directories(PhosphorAnimationQmlShared
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
            $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
        PRIVATE
            # Same bare-`__has_include(<PhosphorCurve.h>)` resolution as the
            # PhosphorAnimationQml target above — see the comment there.
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/PhosphorAnimation>
    )

    # The SHARED variant compiles the same sources under a different target
    # name; set the export define so PHOSPHORANIMATION_EXPORT resolves to
    # visibility("default") on the SHARED build too.
    target_compile_definitions(PhosphorAnimationQmlShared PRIVATE
        PhosphorAnimation_EXPORTS
    )

    target_link_libraries(PhosphorAnimationQmlShared
        PUBLIC
            PhosphorAnimation::PhosphorAnimation
            Qt6::Core
            Qt6::Gui
            Qt6::Quick
            Qt6::Qml
    )

    set_target_properties(PhosphorAnimationQmlShared PROPERTIES
        VERSION ${PHOSPHORANIMATION_VERSION}
        SOVERSION 0
    )

    add_library(PhosphorAnimation::PhosphorAnimationQmlShared ALIAS PhosphorAnimationQmlShared)
endif()

# ===============================================================================
# Tests
# ===============================================================================

if(CMAKE_PROJECT_NAME STREQUAL "PhosphorAnimation" OR PHOSPHOR_LIBS_TESTS)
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

phosphor_install_targets(TARGETS PhosphorAnimationCore EXPORT PhosphorAnimationCoreTargets)
phosphor_install_targets(TARGETS PhosphorAnimationShaders EXPORT PhosphorAnimationShadersTargets)
phosphor_install_targets(TARGETS PhosphorAnimation EXPORT PhosphorAnimationTargets)

phosphor_install_devel(FILES ${phosphoranimation_core_public_HDRS} ${phosphoranimation_shaders_public_HDRS} ${phosphoranimation_public_HDRS} ${phosphoranimation_qml_HDRS}
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorAnimation
)
phosphor_install_devel(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimation/phosphoranimationcore_export.h
    ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimation/phosphoranimationshaders_export.h
    ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimation/phosphoranimation_export.h
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorAnimation
)

phosphor_install_devel(EXPORT PhosphorAnimationCoreTargets
    FILE PhosphorAnimationCoreTargets.cmake
    NAMESPACE PhosphorAnimation::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimationCore
)
phosphor_install_devel(EXPORT PhosphorAnimationShadersTargets
    FILE PhosphorAnimationShadersTargets.cmake
    NAMESPACE PhosphorAnimation::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimationShaders
)
phosphor_install_devel(EXPORT PhosphorAnimationTargets
    FILE PhosphorAnimationTargets.cmake
    NAMESPACE PhosphorAnimation::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimation
)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorAnimationCoreConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationCoreConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimationCore
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationCoreConfigVersion.cmake"
    VERSION ${PHOSPHORANIMATION_VERSION}
    COMPATIBILITY SameMajorVersion
)
phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationCoreConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationCoreConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimationCore
)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorAnimationShadersConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationShadersConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimationShaders
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationShadersConfigVersion.cmake"
    VERSION ${PHOSPHORANIMATION_VERSION}
    COMPATIBILITY SameMajorVersion
)
phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationShadersConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationShadersConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimationShaders
)
phosphor_static_qml_import_dir(PHOSPHOR_STATIC_QML_IMPORT_DIR)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorAnimationConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimation
    PATH_VARS PHOSPHOR_STATIC_QML_IMPORT_DIR
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationConfigVersion.cmake"
    VERSION ${PHOSPHORANIMATION_VERSION}
    COMPATIBILITY SameMajorVersion
)
phosphor_install_static_qml_module(PhosphorAnimationQml EXPORT PhosphorAnimationTargets)

phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAnimationConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAnimation
)

# QML module install (SHARED variant): the plugin in the QML directory, and the
# backing library, which a program links for QtQuickClockManager and
# PhosphorCurve, in the libdir and the export set.
if(PHOSPHOR_ANIMATION_QML_INSTALL)
    phosphor_install_qml_module(PhosphorAnimationQmlShared EXPORT PhosphorAnimationTargets)
endif()
