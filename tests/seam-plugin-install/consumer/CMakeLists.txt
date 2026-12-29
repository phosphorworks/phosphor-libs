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

set(CMAKE_CXX_STANDARD 23)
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

# Installed packages must export the repository ABI digest both as target
# property PHOSPHOR_REPOSITORY_DIGEST and via PhosphorPathsConfig's variable.
get_target_property(_installed_repo PhosphorRegistry::PhosphorRegistry PHOSPHOR_REPOSITORY)
get_target_property(_installed_digest PhosphorRegistry::PhosphorRegistry PHOSPHOR_REPOSITORY_DIGEST)
string(LENGTH "${_installed_digest}" _installed_digest_len)
if(NOT _installed_digest_len EQUAL 16 OR NOT _installed_digest MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "Installed PhosphorRegistry::PhosphorRegistry has invalid PHOSPHOR_REPOSITORY_DIGEST: \"${_installed_digest}\"")
endif()
if(NOT PHOSPHOR_REPO_ABI_DIGEST_${_installed_repo} STREQUAL _installed_digest)
    message(FATAL_ERROR "PhosphorPathsConfig PHOSPHOR_REPO_ABI_DIGEST_${_installed_repo} (\"${PHOSPHOR_REPO_ABI_DIGEST_${_installed_repo}}\") does not match PhosphorRegistry::PhosphorRegistry PHOSPHOR_REPOSITORY_DIGEST (\"${_installed_digest}\")")
endif()

if(SEAM_CONSUMER_EMBED)
    set(PHOSPHOR_EMBED_APP "example")
endif()

# A library of this project, installed as the libraries of a Phosphor
# repository are.
add_library(seam_consumer_core SHARED core.cpp)
target_include_directories(seam_consumer_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(seam_consumer_core PUBLIC Qt6::Core)
phosphor_install_targets(TARGETS seam_consumer_core)

add_subdirectory(static)
add_subdirectory(unused)

add_library(example_seam_plugin MODULE plugin.cpp)
set_target_properties(example_seam_plugin PROPERTIES PREFIX "")
target_link_libraries(example_seam_plugin PRIVATE seam_consumer_core seam_consumer_static PhosphorRegistry::PhosphorRegistry)
phosphor_install_seam_plugin(example_seam_plugin SEAM example-seam)
phosphor_install_abi_manifest(
    DESTINATION "${CMAKE_INSTALL_DATADIR}/seam-plugin-consumer"
    FOR example_seam_plugin
)
# The same plugin, without the repository that only the plugin brings.
phosphor_install_abi_manifest(
    DESTINATION "${CMAKE_INSTALL_DATADIR}/seam-plugin-consumer"
    FOR example_seam_plugin
    REPOSITORIES PhosphorLibs
    FILENAME host-abi.txt
)

# The closure that a stamp reads. The probe is configured, never built. It
# links ExampleRepoB, an installed Phosphor library that links ExampleRepoA
# PRIVATE. The export lists ExampleRepoA only as a dependent library. The
# probe also links ExampleRepoC, which only probe/ can see, and
# seam_consumer_late, which late/ defines after probe/ ends. The stamp must
# have all four repositories. late/ builds and installs its library.
add_library(ExampleRepoA::Library SHARED IMPORTED)
set_target_properties(ExampleRepoA::Library PROPERTIES
    IMPORTED_CONFIGURATIONS RELEASE
    IMPORTED_LOCATION_RELEASE "${CMAKE_BINARY_DIR}/libExampleRepoA.so.0"
    PHOSPHOR_REPOSITORY ExampleRepoA
    PHOSPHOR_REPOSITORY_VERSION 2.7.1
    PHOSPHOR_REPOSITORY_DIGEST 1111222233334444)
add_library(ExampleRepoB::Library SHARED IMPORTED)
set_target_properties(ExampleRepoB::Library PROPERTIES
    IMPORTED_CONFIGURATIONS RELEASE
    IMPORTED_LOCATION_RELEASE "${CMAKE_BINARY_DIR}/libExampleRepoB.so.0"
    IMPORTED_LINK_DEPENDENT_LIBRARIES_RELEASE ExampleRepoA::Library
    PHOSPHOR_REPOSITORY ExampleRepoB
    PHOSPHOR_REPOSITORY_VERSION 3.1.0
    PHOSPHOR_REPOSITORY_DIGEST 5555666677778888)
add_subdirectory(probe)
add_subdirectory(late)
function(_seam_check_closure_probe)
    get_target_property(_abi seam_closure_probe PHOSPHOR_SEAM_ABI)
    get_target_property(_consumer_digest seam_consumer_core PHOSPHOR_REPOSITORY_DIGEST)
    set(_expected "ExampleRepoA 2.7+1111222233334444;ExampleRepoB 3.1+5555666677778888;ExampleRepoC 5.0;SeamPluginConsumer 4.5+${_consumer_digest}")
    if(NOT _abi STREQUAL _expected)
        message(FATAL_ERROR "The stamp of seam_closure_probe is \"${_abi}\", not \"${_expected}\"")
    endif()
endfunction()
# This check runs after the stamp, because probe/ deferred the stamp to the
# end of this directory first.
cmake_language(DEFER CALL _seam_check_closure_probe)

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
    phosphor_embedded_dirs(LIBDIR _libdir LICENSEDIR _licensedir)
else()
    set(_libdir "${CMAKE_INSTALL_LIBDIR}")
    set(_licensedir "${CMAKE_INSTALL_DATADIR}/licenses/phosphor-libs")
endif()
get_target_property(_consumer_digest seam_consumer_core PHOSPHOR_REPOSITORY_DIGEST)
if(_consumer_digest STREQUAL "e3b0c44298fc1c14")
    message(FATAL_ERROR "SeamPluginConsumer digest matched the empty-header digest. The build did not hash include/seam_consumer_core.h.")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/seam-dirs.cmake"
    "set(SEAM_PLUGIN_DIR \"${_plugindir}/phosphor-works/example-seam\")\n"
    "set(SEAM_LIBRARY_DIR \"${_libdir}\")\n"
    "set(SEAM_LICENSE_DIR \"${_licensedir}\")\n"
    "set(SEAM_MANIFEST_DIR \"${CMAKE_INSTALL_DATADIR}/seam-plugin-consumer\")\n"
    "set(SEAM_CONSUMER_DIGEST \"${_consumer_digest}\")\n")
