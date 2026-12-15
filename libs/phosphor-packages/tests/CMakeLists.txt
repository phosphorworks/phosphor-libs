# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

# PhosphorPackages unit tests. Headless, and with no network: the sources
# that they fetch are Git repositories and archives that each test makes.

find_package(Qt6 REQUIRED COMPONENTS Test)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    function(phosphor_apply_test_isolation _target)
    endfunction()
endif()

function(phosphor_packages_add_test _name)
    add_executable(${_name} ${ARGN})
    set_target_properties(${_name} PROPERTIES AUTOMOC ON)
    target_link_libraries(${_name}
        PRIVATE
            Qt6::Test
            Qt6::Core
            PhosphorPackages::PhosphorPackages
            LibArchive::LibArchive
    )
    add_test(NAME ${_name} COMMAND ${_name})
    phosphor_apply_test_isolation(${_name})
    set_tests_properties(${_name} PROPERTIES LABELS "phosphorpackages")
endfunction()

phosphor_packages_add_test(phosphor_packages_test_version test_version.cpp)
phosphor_packages_add_test(phosphor_packages_test_manifest test_manifest.cpp)
phosphor_packages_add_test(phosphor_packages_test_store test_store.cpp)
# The fetch and install tests make Git repositories and fetch from them.
find_program(PHOSPHOR_PACKAGES_GIT git)
if(PHOSPHOR_PACKAGES_GIT)
    phosphor_packages_add_test(phosphor_packages_test_fetch test_fetch.cpp TestRepos.h)
    phosphor_packages_add_test(phosphor_packages_test_installer test_installer.cpp TestRepos.h)
    phosphor_packages_add_test(phosphor_packages_test_index test_index.cpp TestRepos.h)
else()
    message(WARNING "phosphor-packages: no git program, so the fetch and install tests are not built")
endif()

phosphor_packages_add_test(phosphor_packages_test_benchmark test_packages_benchmark.cpp)
set_target_properties(phosphor_packages_test_benchmark PROPERTIES UNITY_BUILD OFF)
set_property(TEST phosphor_packages_test_benchmark APPEND PROPERTY LABELS "bench")

phosphor_packages_add_test(phosphor_packages_test_dod test_packages_dod.cpp)
set_target_properties(phosphor_packages_test_dod PROPERTIES UNITY_BUILD OFF)
target_link_libraries(phosphor_packages_test_dod PRIVATE ${CMAKE_DL_LIBS})
