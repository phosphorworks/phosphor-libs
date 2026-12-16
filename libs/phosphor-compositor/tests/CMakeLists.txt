# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 REQUIRED COMPONENTS Test DBus)

# Shared test isolation: a private D-Bus session (so a test that touches D-Bus
# cannot activate the INSTALLED daemon, which then holds the test's stdout pipe
# open and hangs ctest after the test itself passed) plus a per-target XDG
# sandbox. CMAKE_CURRENT_LIST_DIR, not CMAKE_SOURCE_DIR: the latter is the repo
# root in-tree but this LIBRARY's directory in a standalone configure. The
# relative walk reaches the repo root from either, and the EXISTS guard covers a
# genuine extracted `git subtree split` where the module is not in the subtree.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    # Stand-ins so the call sites below need no guard of their own.
    function(phosphor_apply_test_isolation _target)
    endfunction()
endif()

function(pcomp_add_decision_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name}
        PRIVATE
            PhosphorCompositor::PhosphorCompositor
            Qt6::Core
            Qt6::Test
    )
    add_test(NAME ${name} COMMAND ${name})
    phosphor_apply_test_isolation(${name})
    set_property(TEST ${name} APPEND PROPERTY LABELS "phosphorcompositor")
endfunction()

pcomp_add_decision_test(pcomp_test_centring_decisions test_centring_decisions.cpp)
pcomp_add_decision_test(pcomp_test_desktop_arrival_parks test_desktop_arrival_parks.cpp)
pcomp_add_decision_test(pcomp_test_desktop_move_stash test_desktop_move_stash.cpp)
pcomp_add_decision_test(pcomp_test_drag_policy_transition test_drag_policy_transition.cpp)
pcomp_add_decision_test(pcomp_test_gesture_end_decisions test_gesture_end_decisions.cpp)
pcomp_add_decision_test(pcomp_test_ihost test_ihost.cpp)
pcomp_add_decision_test(pcomp_test_minimize_float_marks test_minimize_float_marks.cpp)
pcomp_add_decision_test(pcomp_test_pixel_size_decisions test_pixel_size_decisions.cpp)
pcomp_add_decision_test(pcomp_test_placement_statement test_placement_statement.cpp)
pcomp_add_decision_test(pcomp_test_pretile_decisions test_pretile_decisions.cpp)
pcomp_add_decision_test(pcomp_test_running_windows_decisions test_running_windows_decisions.cpp)
pcomp_add_decision_test(pcomp_test_scroll_decisions test_scroll_decisions.cpp)
pcomp_add_decision_test(pcomp_test_stack_decisions test_stack_decisions.cpp)
pcomp_add_decision_test(pcomp_test_strip_keys test_strip_keys.cpp)
pcomp_add_decision_test(pcomp_test_untile_decisions test_untile_decisions.cpp)
pcomp_add_decision_test(pcomp_test_window_context_edge test_window_context_edge.cpp)
pcomp_add_decision_test(pcomp_test_window_context_hold test_window_context_hold.cpp)
pcomp_add_decision_test(pcomp_test_window_flag_edges test_window_flag_edges.cpp)
pcomp_add_decision_test(pcomp_test_window_screen_decisions test_window_screen_decisions.cpp)

add_executable(pcomp_test_placement_transport
    test_placement_transport.cpp
)
target_link_libraries(pcomp_test_placement_transport
    PRIVATE
        PhosphorCompositor::PhosphorCompositor
        Qt6::DBus
        Qt6::Test
)
add_test(NAME pcomp_test_placement_transport COMMAND pcomp_test_placement_transport)
phosphor_apply_test_isolation(pcomp_test_placement_transport)
set_property(TEST pcomp_test_placement_transport APPEND PROPERTY LABELS "phosphorcompositor")

pcomp_add_decision_test(pcomp_test_placement_drag_tracker test_placement_drag_tracker.cpp)
pcomp_add_decision_test(pcomp_test_placement_handlers test_placement_handlers.cpp)
pcomp_add_decision_test(pcomp_test_placement_tiling_handler test_placement_tiling_handler.cpp)

add_executable(pcomp_test_compositor_benchmark
    test_compositor_benchmark.cpp
)
set_target_properties(pcomp_test_compositor_benchmark PROPERTIES UNITY_BUILD OFF)
target_link_libraries(pcomp_test_compositor_benchmark
    PRIVATE
        PhosphorCompositor::PhosphorCompositor
        Qt6::Core
        Qt6::Test
)
add_test(NAME pcomp_test_compositor_benchmark COMMAND pcomp_test_compositor_benchmark)
phosphor_apply_test_isolation(pcomp_test_compositor_benchmark)
set_property(TEST pcomp_test_compositor_benchmark APPEND PROPERTY LABELS "phosphorcompositor" "bench")

add_executable(pcomp_test_compositor_dod
    test_compositor_dod.cpp
)
set_target_properties(pcomp_test_compositor_dod PROPERTIES UNITY_BUILD OFF)
target_link_libraries(pcomp_test_compositor_dod
    PRIVATE
        PhosphorCompositor::PhosphorCompositor
        Qt6::Core
        Qt6::Test
        ${CMAKE_DL_LIBS}
)
add_test(NAME pcomp_test_compositor_dod COMMAND pcomp_test_compositor_dod)
phosphor_apply_test_isolation(pcomp_test_compositor_dod)
set_property(TEST pcomp_test_compositor_dod APPEND PROPERTY LABELS "phosphorcompositor")
