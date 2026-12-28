# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Fixture project for phosphor_libs_seam_plugin_stamp. It puts a shared library
# in libs/core/ and seven seam plugins in plugins/. Keeping plugins in a
# subdirectory excludes root CMAKE_CONFIGURE_DEPENDS from their AUTOMOC
# depfiles.
cmake_minimum_required(VERSION 3.23)
project(SeamStampConsumer VERSION 1.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core)
include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")

add_subdirectory(libs/core)
add_subdirectory(plugins)

phosphor_write_abi_manifest(OUTPUT "${CMAKE_BINARY_DIR}/abi-manifest.txt" FOR stamp_core)

add_executable(print_abi print_abi.cpp)
target_link_libraries(print_abi PRIVATE Qt6::Core)
