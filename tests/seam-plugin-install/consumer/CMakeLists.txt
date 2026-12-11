# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# A program outside the tree with a seam plugin, installed with
# phosphor_install_seam_plugin() from an installed phosphor-libs.
# ../RunInstallTest.cmake configures it against a DESTDIR, with
# SEAM_CONSUMER_EMBED ON as an app that embeds the libraries and OFF as a
# developer install.

cmake_minimum_required(VERSION 3.23)
project(SeamPluginConsumer VERSION 4.5.6 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
include(GNUInstallDirs)

find_package(Qt6 6.11 REQUIRED COMPONENTS Core)
# PhosphorPaths brings PhosphorSuite.cmake, and PhosphorRegistry an imported
# Phosphor library whose exported properties name its repository.
foreach(_package IN ITEMS PhosphorPaths PhosphorRegistry)
    find_package(${_package} CONFIG REQUIRED)
    cmake_path(IS_PREFIX PHOSPHOR_EXPECTED_PREFIX "${${_package}_DIR}" NORMALIZE _from_prefix)
    if(NOT _from_prefix)
        message(FATAL_ERROR "${_package} came from ${${_package}_DIR}, not from ${PHOSPHOR_EXPECTED_PREFIX}")
    endif()
endforeach()

if(SEAM_CONSUMER_EMBED)
    set(PHOSPHOR_EMBED_APP "example")
endif()

# A library of this project, installed as the libraries of a Phosphor
# repository are.
add_library(seam_consumer_core SHARED core.cpp)
target_link_libraries(seam_consumer_core PUBLIC Qt6::Core)
phosphor_install_targets(TARGETS seam_consumer_core)

add_library(example_seam_plugin MODULE plugin.cpp)
set_target_properties(example_seam_plugin PROPERTIES PREFIX "")
target_link_libraries(example_seam_plugin PRIVATE seam_consumer_core PhosphorRegistry::PhosphorRegistry)
phosphor_install_seam_plugin(example_seam_plugin SEAM example-seam)

# Prints each entry of a plugin's "Abi", one per line.
add_executable(print_seam_abi print_seam_abi.cpp)
target_link_libraries(print_seam_abi PRIVATE Qt6::Core)

# The directories the checks expect, relative to the install prefix.
if(DEFINED KDE_INSTALL_QTPLUGINDIR)
    set(_plugindir "${KDE_INSTALL_QTPLUGINDIR}")
else()
    set(_plugindir "${QT6_INSTALL_PLUGINS}")
endif()
if(SEAM_CONSUMER_EMBED)
    phosphor_embedded_dirs(LIBDIR _libdir)
else()
    set(_libdir "${CMAKE_INSTALL_LIBDIR}")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/seam-dirs.cmake"
    "set(SEAM_PLUGIN_DIR \"${_plugindir}/phosphor-works/example-seam\")\n"
    "set(SEAM_LIBRARY_DIR \"${_libdir}\")\n")
