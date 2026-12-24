# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# PhosphorAudio — native PipeWire audio spectrum provider for Phosphor shells.
#
# A Qt6/C++23 library providing audio spectrum data to shell components
# (overlays, desktop effects, panel widgets, lock screen animations, etc.)
# via a backend-agnostic interface:
#
#   • IAudioSpectrumProvider — abstract QObject interface for spectrum data.
#   • PipeWireSpectrumProvider — native libpipewire capture backend with a
#     lock-free SPSC AudioRingBuffer and SpectrumAnalyzer FFT pipeline.
#   • SpectrumAnalyzer — QObject-free data-oriented radix-2 FFT and logarithmic
#     band analyzer with zero steady-state heap allocations.
#   • AudioRingBuffer — lock-free SPSC ring buffer for interleaved stereo PCM.
#   • AudioDefaults — bar count, framerate, and analysis bounds.
#
# Public API links Qt6::Core only. libpipewire-0.3 links PRIVATE behind a pimpl
# so consumers do not depend on PipeWire headers transitively.

cmake_minimum_required(VERSION 3.20)

set(PHOSPHORAUDIO_VERSION "0.1.0")

# The Qt floor this library requires AND advertises in its generated
# PhosphorAudioConfig.cmake. Taken from the top-level QT_MIN_VERSION when built in-tree so
# the two cannot drift, with its own value for a STANDALONE build, where that
# variable does not exist. The fallback is not optional: the Config template
# substitutes this, and an undefined variable expands to nothing and ships a config
# whose find_dependency(Qt6 ...) carries no version floor at all.
if(DEFINED QT_MIN_VERSION)
    set(PHOSPHORAUDIO_QT_MIN ${QT_MIN_VERSION})
else()
    set(PHOSPHORAUDIO_QT_MIN "6.11.0")
endif()

if(NOT PROJECT_VERSION)
    project(PhosphorAudio VERSION ${PHOSPHORAUDIO_VERSION} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
endif()

include(GenerateExportHeader)

# ═══════════════════════════════════════════════════════════════════════════════
# Dependencies
# ═══════════════════════════════════════════════════════════════════════════════

find_package(Qt6 ${PHOSPHORAUDIO_QT_MIN} REQUIRED COMPONENTS Core)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3>=1.0.0)

if(COMMAND add_feature_info)
    add_feature_info("PipeWire"
                     PIPEWIRE_FOUND
                     "Native PipeWire audio capture for phosphor-audio")
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# PhosphorAudio Library
# ═══════════════════════════════════════════════════════════════════════════════

set(phosphoraudio_SRCS
    src/pipewirespectrumprovider.cpp
    src/spectrumanalyzer.cpp
)

set(phosphoraudio_public_HDRS
    include/PhosphorAudio/AudioDefaults.h
    include/PhosphorAudio/AudioRingBuffer.h
    include/PhosphorAudio/IAudioSpectrumProvider.h
    include/PhosphorAudio/PhosphorAudio.h
    include/PhosphorAudio/PipeWireSpectrumProvider.h
    include/PhosphorAudio/SpectrumAnalyzer.h
)

add_library(PhosphorAudio SHARED
    ${phosphoraudio_public_HDRS}
    ${phosphoraudio_SRCS}
)

add_library(PhosphorAudio::PhosphorAudio ALIAS PhosphorAudio)

generate_export_header(PhosphorAudio
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAudio/phosphoraudio_export.h
    EXPORT_MACRO_NAME PHOSPHORAUDIO_EXPORT
)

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

target_include_directories(PhosphorAudio
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${KDE_INSTALL_INCLUDEDIR}>
)

target_compile_features(PhosphorAudio PUBLIC cxx_std_23)

target_link_libraries(PhosphorAudio
    PUBLIC
        Qt6::Core
    PRIVATE
        PkgConfig::PIPEWIRE
)

set_target_properties(PhosphorAudio PROPERTIES
    VERSION ${PHOSPHORAUDIO_VERSION}
    SOVERSION 0
)

# ═══════════════════════════════════════════════════════════════════════════════
# Tests
# ═══════════════════════════════════════════════════════════════════════════════

if(CMAKE_PROJECT_NAME STREQUAL "PhosphorAudio" OR PHOSPHOR_LIBS_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ═══════════════════════════════════════════════════════════════════════════════
# Install
# ═══════════════════════════════════════════════════════════════════════════════

if(NOT COMMAND phosphor_install_targets)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/PhosphorSuite.cmake")
endif()
phosphor_install_targets(TARGETS PhosphorAudio EXPORT PhosphorAudioTargets)

phosphor_install_devel(FILES ${phosphoraudio_public_HDRS}
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorAudio
)
phosphor_install_devel(FILES ${CMAKE_CURRENT_BINARY_DIR}/PhosphorAudio/phosphoraudio_export.h
    DESTINATION ${KDE_INSTALL_INCLUDEDIR}/PhosphorAudio
)

phosphor_install_devel(EXPORT PhosphorAudioTargets
    FILE PhosphorAudioTargets.cmake
    NAMESPACE PhosphorAudio::
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAudio
)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PhosphorAudioConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAudioConfig.cmake"
    INSTALL_DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAudio
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAudioConfigVersion.cmake"
    VERSION ${PHOSPHORAUDIO_VERSION}
    COMPATIBILITY SameMajorVersion
)
phosphor_install_devel(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAudioConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PhosphorAudioConfigVersion.cmake"
    DESTINATION ${KDE_INSTALL_LIBDIR}/cmake/PhosphorAudio
)
