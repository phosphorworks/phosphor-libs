# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 REQUIRED COMPONENTS Test)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    function(phosphor_apply_test_isolation _target)
    endfunction()
endif()

function(phosphoridentity_add_test name)
    add_executable(${name} ${name}.cpp)
    set_target_properties(${name} PROPERTIES AUTOMOC ON)
    target_link_libraries(${name}
        PRIVATE
            PhosphorIdentity::PhosphorIdentity
            Qt6::Core
            Qt6::Test
    )
    add_test(NAME ${name} COMMAND ${name})
    phosphor_apply_test_isolation(${name})
    set_tests_properties(${name} PROPERTIES LABELS "phosphoridentity")
endfunction()

phosphoridentity_add_test(test_identity_benchmark)
set_target_properties(test_identity_benchmark PROPERTIES UNITY_BUILD OFF)
set_property(TEST test_identity_benchmark APPEND PROPERTY LABELS "bench")

phosphoridentity_add_test(test_identity_dod)
target_link_libraries(test_identity_dod PRIVATE ${CMAKE_DL_LIBS})
set_target_properties(test_identity_dod PROPERTIES UNITY_BUILD OFF)
