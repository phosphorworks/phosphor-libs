# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# phosphor_install_seam_plugin(), as a program outside the tree uses it. The
# test installs this build into a DESTDIR, then configures, builds and
# installs consumer/ against it twice: as a developer install and embedded in
# an app (PHOSPHOR_EMBED_APP). Each time it reads the installed plugin's
# RUNPATH with readelf and checks that the run path reaches the installed
# library, and it reads the plugin's ABI stamp. RunInstallTest.cmake does the
# steps.
#
# A DESTDIR install moves only a tree whose package files name relative
# directories (see tests/static-qml-install).
foreach(_phosphor_dir IN ITEMS CMAKE_INSTALL_LIBDIR CMAKE_INSTALL_INCLUDEDIR KDE_INSTALL_LIBDIR KDE_INSTALL_INCLUDEDIR)
    if(IS_ABSOLUTE "${${_phosphor_dir}}")
        message(STATUS "phosphor_libs_seam_plugin_install: not built, ${_phosphor_dir} is absolute")
        return()
    endif()
endforeach()

# GNU readelf and llvm-readelf print the same format, which the checks read.
# eu-readelf does not.
find_program(PHOSPHOR_READELF NAMES readelf llvm-readelf REQUIRED)
get_target_property(_phosphor_seam_repository PhosphorRegistry PHOSPHOR_REPOSITORY)
get_target_property(_phosphor_seam_repository_version PhosphorRegistry PHOSPHOR_REPOSITORY_VERSION)
get_target_property(_phosphor_seam_repository_digest PhosphorRegistry PHOSPHOR_REPOSITORY_DIGEST)

add_test(NAME phosphor_libs_seam_plugin_install
    COMMAND ${CMAKE_COMMAND}
        "-DPHOSPHOR_BUILD_DIR=${CMAKE_BINARY_DIR}"
        "-DPHOSPHOR_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}"
        "-DPHOSPHOR_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/work"
        "-DPHOSPHOR_CONSUMER_DIR=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
        "-DPHOSPHOR_GENERATOR=${CMAKE_GENERATOR}"
        "-DPHOSPHOR_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        "-DPHOSPHOR_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DPHOSPHOR_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DPHOSPHOR_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DPHOSPHOR_READELF=${PHOSPHOR_READELF}"
        "-DPHOSPHOR_REPOSITORY=${_phosphor_seam_repository}"
        "-DPHOSPHOR_REPOSITORY_VERSION=${_phosphor_seam_repository_version}"
        "-DPHOSPHOR_REPOSITORY_DIGEST=${_phosphor_seam_repository_digest}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/RunInstallTest.cmake"
)
# The install tests share the build tree's install_manifest.txt.
set_tests_properties(phosphor_libs_seam_plugin_install PROPERTIES
    TIMEOUT 600
    LABELS install
    RESOURCE_LOCK phosphor_libs_install_tree
)
