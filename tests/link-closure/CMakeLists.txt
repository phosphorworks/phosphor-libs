# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The link closure of PhosphorSuite.cmake (_phosphor_link_closure) on a
# fixture. The configure of the fixture fails when the closure leaves out a
# target that it must hold (fixture/CMakeLists.txt).

include("${PROJECT_SOURCE_DIR}/cmake/PhosphorTestIsolation.cmake")

add_test(NAME phosphor_link_closure
    COMMAND ${CMAKE_COMMAND} -E env --unset=CMAKE_PREFIX_PATH
        ${CMAKE_COMMAND} --fresh -S "${CMAKE_CURRENT_SOURCE_DIR}/fixture"
        -B "${CMAKE_CURRENT_BINARY_DIR}/work" -G "${CMAKE_GENERATOR}"
        "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        "-DPHOSPHOR_LIBS_CMAKE_DIR=${PROJECT_SOURCE_DIR}/cmake"
)
set_tests_properties(phosphor_link_closure PROPERTIES LABELS closure)
phosphor_apply_command_test_isolation(phosphor_link_closure)
