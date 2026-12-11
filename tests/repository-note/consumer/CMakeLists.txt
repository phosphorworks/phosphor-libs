# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The project of the test phosphor_libs_repository_note: one shared library
# that phosphor_install_targets() marks with its repository.
cmake_minimum_required(VERSION 3.29)
project(phosphor_note_consumer VERSION 0.4.0 LANGUAGES CXX)
include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")

add_library(note_consumer SHARED note_consumer.cpp)
phosphor_install_targets(TARGETS note_consumer)
