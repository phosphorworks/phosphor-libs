# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Tests incremental AUTOMOC invalidation for phosphor_stamp_seam_plugin() on a
# standalone project in consumer/. RunStampTest.cmake builds a shared library
# and seven seam plugins in a subdirectory. It edits an unrelated public header
# that no plugin includes. It then runs an incremental build without cleaning
# or reconfiguring by hand. Every plugin must embed the new ABI digest. The
# script also checks double reconfigures, stamp upgrades and no-op reconfigures.
#
# The project builds with Ninja, whatever the generator of this build, so
# depfile mode is always exercised. With no Ninja, the test is skipped.
include("${PROJECT_SOURCE_DIR}/cmake/PhosphorTestIsolation.cmake")
find_program(PHOSPHOR_READELF NAMES readelf llvm-readelf REQUIRED)
find_program(PHOSPHOR_NINJA NAMES ninja ninja-build)

add_test(NAME phosphor_libs_seam_plugin_stamp
    COMMAND ${CMAKE_COMMAND}
        "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}"
        "-DPHOSPHOR_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/work"
        "-DPHOSPHOR_CONSUMER_DIR=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
        "-DPHOSPHOR_NINJA=${PHOSPHOR_NINJA}"
        "-DPHOSPHOR_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DPHOSPHOR_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DPHOSPHOR_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DPHOSPHOR_READELF=${PHOSPHOR_READELF}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/RunStampTest.cmake"
)
set_tests_properties(phosphor_libs_seam_plugin_stamp PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
phosphor_apply_command_test_isolation(phosphor_libs_seam_plugin_stamp)
