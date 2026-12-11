# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The closure probe. This directory ends before ../late defines a library that
# the probe links. ExampleRepoC is imported here, local to this directory, as
# a find_package() call here would import it. The top-level directory cannot
# see it.

add_library(ExampleRepoC::Library SHARED IMPORTED)
set_target_properties(ExampleRepoC::Library PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_BINARY_DIR}/libExampleRepoC.so.0"
    PHOSPHOR_REPOSITORY ExampleRepoC
    PHOSPHOR_REPOSITORY_VERSION 5.0.2)

add_library(seam_closure_probe MODULE EXCLUDE_FROM_ALL probe.cpp)
target_link_libraries(seam_closure_probe PRIVATE ExampleRepoB::Library ExampleRepoC::Library seam_consumer_late)
phosphor_stamp_seam_plugin(seam_closure_probe)
