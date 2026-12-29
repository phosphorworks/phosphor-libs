# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 REQUIRED COMPONENTS Test)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    function(phosphor_apply_test_isolation _target)
    endfunction()
endif()

function(phosphor_layout_api_add_test _name)
    add_executable(${_name} ${ARGN})
    set_target_properties(${_name} PROPERTIES AUTOMOC ON UNITY_BUILD OFF)
    target_link_libraries(${_name}
        PRIVATE
            Qt6::Test
            Qt6::Core
            PhosphorLayoutApi::PhosphorLayoutApi
    )
    add_test(NAME ${_name} COMMAND ${_name})
    phosphor_apply_test_isolation(${_name})
    set_tests_properties(${_name} PROPERTIES LABELS "phosphorlayoutapi")
endfunction()

phosphor_layout_api_add_test(test_layout_api_benchmark test_layout_api_benchmark.cpp)
set_property(TEST test_layout_api_benchmark APPEND PROPERTY LABELS "bench")

phosphor_layout_api_add_test(test_layout_id test_layout_id.cpp)

phosphor_layout_api_add_test(test_layout_api_dod test_layout_api_dod.cpp)
target_link_libraries(test_layout_api_dod PRIVATE ${CMAKE_DL_LIBS})
