# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# phosphor_install_qml_module (cmake/PhosphorSuite.cmake) on a fixture: a
# SHARED QML module and a program that links its backing library and loads the
# module from the installed import directory. RunInstallTest.cmake builds and
# installs the fixture into a DESTDIR, once as a developer install and once
# embedded in an app, checks where each file goes, and runs the program. The
# program shows that the plugin finds its backing library through its run path,
# and that the program and the QML engine share one copy of the module's state.
# A third case names a QML module that no library installs, and the configure
# must fail.

include("${PROJECT_SOURCE_DIR}/cmake/PhosphorTestIsolation.cmake")

foreach(_mode IN ITEMS developer embedded unknown)
    add_test(NAME phosphor_libs_shared_qml_install_${_mode}
        COMMAND ${CMAKE_COMMAND}
            "-DPHOSPHOR_MODE=${_mode}"
            "-DPHOSPHOR_LIBS_CMAKE_DIR=${PROJECT_SOURCE_DIR}/cmake"
            "-DPHOSPHOR_FIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixture"
            "-DPHOSPHOR_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/work-${_mode}"
            "-DPHOSPHOR_GENERATOR=${CMAKE_GENERATOR}"
            "-DPHOSPHOR_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
            "-DPHOSPHOR_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            "-DPHOSPHOR_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/RunInstallTest.cmake"
    )
    set_tests_properties(phosphor_libs_shared_qml_install_${_mode} PROPERTIES
        TIMEOUT 300
        LABELS install
    )
    phosphor_apply_command_test_isolation(phosphor_libs_shared_qml_install_${_mode})
endforeach()
