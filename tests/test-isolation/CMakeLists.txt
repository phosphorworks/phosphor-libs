# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# phosphor_gtest_discover_tests(), phosphor_apply_test_isolation(),
# phosphor_apply_command_test_isolation(), phosphor_add_test_data_dirs() and
# phosphor_check_test_isolation() on a project of their own (consumer/).
# RunIsolationTest.cmake configures and builds it, runs its tests, and checks
# that the configure fails when a target uses a plain gtest_discover_tests(),
# when a test has an environment of its own without an appearance socket, and
# when a test misuses XDG_DATA_DIRS.
include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorTestIsolation.cmake")

add_test(NAME phosphor_libs_gtest_isolation
    COMMAND ${CMAKE_COMMAND}
        "-DPHOSPHOR_MODULE=${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorTestIsolation.cmake"
        "-DPHOSPHOR_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/work"
        "-DPHOSPHOR_CONSUMER_DIR=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
        "-DPHOSPHOR_GENERATOR=${CMAKE_GENERATOR}"
        "-DPHOSPHOR_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        "-DPHOSPHOR_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DPHOSPHOR_CTEST=${CMAKE_CTEST_COMMAND}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/RunIsolationTest.cmake"
)
set_tests_properties(phosphor_libs_gtest_isolation PROPERTIES TIMEOUT 300)
phosphor_apply_command_test_isolation(phosphor_libs_gtest_isolation)
