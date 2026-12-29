# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The project of the test phosphor_libs_repository_note: one shared library
# that phosphor_install_targets() marks with its repository and public-header
# ABI digest.
cmake_minimum_required(VERSION 3.29)
project(phosphor_note_consumer VERSION 0.4.0 LANGUAGES CXX)
include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")

add_library(note_consumer SHARED note_consumer.cpp)
target_include_directories(note_consumer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
phosphor_install_targets(TARGETS note_consumer)
phosphor_write_abi_manifest(OUTPUT "${CMAKE_BINARY_DIR}/abi-manifest.txt" FOR note_consumer)
phosphor_write_abi_manifest(OUTPUT "${CMAKE_BINARY_DIR}/abi-manifest-all.txt")
# RunNoteTest.cmake also names a repository here that the project does not have.
if(NOTE_MANIFEST_REPOSITORIES)
    phosphor_write_abi_manifest(OUTPUT "${CMAKE_BINARY_DIR}/abi-manifest-some.txt"
        REPOSITORIES ${NOTE_MANIFEST_REPOSITORIES})
endif()
