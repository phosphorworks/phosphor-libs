# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The fixture of the phosphor_libs_shared_qml_install tests: the SHARED QML
# module Fixture.Module, fixture_host, which links its backing library and
# loads the module at run time, and fixture_loader, which links no part of the
# module, so that only the plugin can register it. FIXTURE_MODE is developer,
# embedded or unknown.

cmake_minimum_required(VERSION 3.25)
project(SharedQmlFixture VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.11 REQUIRED COMPONENTS Core Qml)
qt_policy(SET QTP0001 NEW)
# As KDECMakeSettings does in an app: modules get no "lib" prefix. The QML
# engine finds a plugin only with it, so phosphor_install_qml_module sets it.
set(CMAKE_SHARED_MODULE_PREFIX "")

if(NOT FIXTURE_MODE STREQUAL "developer")
    set(PHOSPHOR_EMBED_APP "fixture")
endif()
include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")

# parts/Inner.qml deploys under its alias at the module root, and sub/data.js
# keeps its directory: the developer install puts each one at its deploy path.
set_source_files_properties(parts/Inner.qml PROPERTIES QT_RESOURCE_ALIAS Inner.qml)
qt_add_qml_module(FixtureQml
    URI Fixture.Module
    VERSION 1.0
    SHARED
    SOURCES fixturestate.h fixturestate.cpp
    QML_FILES Probe.qml parts/Inner.qml
    RESOURCES sub/data.js
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Fixture/Module
)
target_compile_definitions(FixtureQml PRIVATE FIXTURE_BUILDING)
set_target_properties(FixtureQml PROPERTIES VERSION 0.1.0 SOVERSION 0)
phosphor_install_qml_module(FixtureQml)

add_executable(fixture_host main.cpp)
target_compile_definitions(fixture_host PRIVATE FIXTURE_LINKS_MODULE)
target_link_libraries(fixture_host PRIVATE FixtureQml Qt6::Qml)
add_executable(fixture_loader main.cpp)
target_link_libraries(fixture_loader PRIVATE Qt6::Qml)
install(TARGETS fixture_host fixture_loader DESTINATION bin)
if(FIXTURE_MODE STREQUAL "developer")
    set_target_properties(fixture_host PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
else()
    phosphor_embedded_dirs(LIBDIR _libdir)
    set_target_properties(fixture_host PROPERTIES INSTALL_RPATH "$ORIGIN/../${_libdir}")
    set(_modules Fixture.Module)
    if(FIXTURE_MODE STREQUAL "unknown")
        set(_modules Fixture.Missing)
    endif()
    phosphor_install_embedded(FOR fixture_host fixture_loader QML_MODULES ${_modules})
endif()
