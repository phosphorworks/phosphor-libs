# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The app of the firewall fixture. FIXTURE_CASE picks the link or include
# directory that the app adds (../CMakeLists.txt lists the cases).

cmake_minimum_required(VERSION 3.25)
project(FixtureApp LANGUAGES CXX)

include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorLinkFirewall.cmake")

set(_source "${CMAKE_BINARY_DIR}/empty.cpp")
file(WRITE "${_source}" "")
add_library(app_core STATIC "${_source}")

if(FIXTURE_CASE STREQUAL "app_include_inherited")
    include_directories("${CMAKE_CURRENT_SOURCE_DIR}/app-include")
endif()

# The library tree, as CPM adds it: its build directory below _deps.
add_subdirectory(lib "${CMAKE_BINARY_DIR}/_deps/fixturelib-build")

if(FIXTURE_CASE STREQUAL "app_link")
    target_link_libraries(fixture_engine PRIVATE app_core)
elseif(FIXTURE_CASE STREQUAL "app_link_transitive")
    target_link_libraries(fixture_bridge INTERFACE app_core)
elseif(FIXTURE_CASE STREQUAL "app_include")
    target_include_directories(fixture_engine PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app-include")
elseif(FIXTURE_CASE STREQUAL "app_include_interface")
    target_include_directories(fixture_bridge INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/app-include>")
endif()
