# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The repository note, public-header ABI digest and ABI manifest that
# phosphor_install_targets() and phosphor_write_abi_manifest() produce, on a
# project of its own (consumer/). RunNoteTest.cmake builds the project, checks
# that the ELF note and manifest match, and verifies clean rebuilds. It also
# checks that .cpp edits and hidden files keep the digest unchanged, and that
# public header edits and additions update the digest. A second copy at another
# path verifies path-independent determinism.
#
# The project builds with Ninja, whatever the generator of this build. Only
# the clean of Ninja deleted the source, so a Makefile build would pass with
# the fault. With no Ninja, the test is skipped.
include("${PROJECT_SOURCE_DIR}/cmake/PhosphorTestIsolation.cmake")
find_program(PHOSPHOR_READELF NAMES readelf llvm-readelf REQUIRED)
find_program(PHOSPHOR_NINJA NAMES ninja ninja-build)

add_test(NAME phosphor_libs_repository_note
    COMMAND ${CMAKE_COMMAND}
        "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}"
        "-DPHOSPHOR_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/work"
        "-DPHOSPHOR_CONSUMER_DIR=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
        "-DPHOSPHOR_NINJA=${PHOSPHOR_NINJA}"
        "-DPHOSPHOR_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DPHOSPHOR_READELF=${PHOSPHOR_READELF}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/RunNoteTest.cmake"
)
set_tests_properties(phosphor_libs_repository_note PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
phosphor_apply_command_test_isolation(phosphor_libs_repository_note)
