# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

# PhosphorWayland unit tests on the offscreen platform. Most tests run without a
# compositor, while test_outputpowermanager runs an in-process libwayland server
# over a socket pair.

find_package(Qt6 REQUIRED COMPONENTS Test)

# Shared test isolation. See phosphor-geometry/tests/CMakeLists.txt for why the
# include walks up from CMAKE_CURRENT_LIST_DIR and why the stand-ins exist.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    function(phosphor_apply_test_isolation _target)
    endfunction()
    function(phosphor_append_test_environment _test_name)
        set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT ${ARGN})
    endfunction()
endif()

function(phosphorwayland_add_test _name)
    add_executable(${_name} ${_name}.cpp)
    set_target_properties(${_name} PROPERTIES AUTOMOC ON)
    target_compile_features(${_name} PRIVATE cxx_std_20)
    target_link_libraries(${_name}
        PRIVATE
            Qt6::Test
            Qt6::Gui
            PhosphorWayland::PhosphorWayland
    )
    add_test(NAME ${_name} COMMAND ${_name})
    phosphor_apply_test_isolation(${_name})
    set_tests_properties(${_name} PROPERTIES LABELS "phosphorwayland")
    # APPEND, never PROPERTIES ENVIRONMENT: a plain set would replace the XDG
    # sandbox phosphor_apply_test_isolation just installed.
    phosphor_append_test_environment(${_name} "QT_QPA_PLATFORM=offscreen")
endfunction()

phosphorwayland_add_test(test_backgroundeffect)
phosphorwayland_add_test(test_wayland_dod)
target_link_libraries(test_wayland_dod PRIVATE ${CMAKE_DL_LIBS})
phosphorwayland_add_test(test_wayland_benchmark)
set_property(TEST test_wayland_benchmark APPEND PROPERTY LABELS "bench")

# OutputPowerManager against an in-process libwayland server over a socket pair.
find_package(Wayland REQUIRED COMPONENTS Server)
set(_pw_test_gen_dir ${CMAKE_CURRENT_BINARY_DIR}/generated-protocols)
file(MAKE_DIRECTORY ${_pw_test_gen_dir})
add_custom_command(
    OUTPUT ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-server-protocol.h
           ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-protocol.c
    COMMAND ${WAYLAND_SCANNER} server-header
            ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/wlr-output-power-management-unstable-v1.xml
            ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-server-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code
            ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/wlr-output-power-management-unstable-v1.xml
            ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-protocol.c
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/wlr-output-power-management-unstable-v1.xml
    COMMENT "PhosphorWayland tests: generating wlr-output-power-management server code"
)
set_source_files_properties(
    ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-protocol.c
    PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON
        SKIP_UNITY_BUILD_INCLUSION ON
)
add_library(phosphorwayland_test_outputpower_server STATIC
    ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-server-protocol.h
    ${_pw_test_gen_dir}/wlr-output-power-management-unstable-v1-protocol.c
)
set_target_properties(phosphorwayland_test_outputpower_server PROPERTIES UNITY_BUILD OFF AUTOMOC OFF)
target_include_directories(phosphorwayland_test_outputpower_server PUBLIC ${_pw_test_gen_dir})
target_link_libraries(phosphorwayland_test_outputpower_server PUBLIC Wayland::Server)

phosphorwayland_add_test(test_outputpowermanager)
target_link_libraries(test_outputpowermanager
    PRIVATE
        phosphorwayland_test_outputpower_server
        Wayland::Client
)
set_tests_properties(test_outputpowermanager PROPERTIES TIMEOUT 30)

# Exercises SessionLockWindow's QWaylandShellSurface contract directly (no live
# compositor needed). Compiles sessionlockwindow.cpp directly because QPA helper
# classes keep hidden symbol visibility inside PhosphorWayland.
set(_pw_session_lock_proto_c "${_ps_gen_dir}/ext-session-lock-v1-protocol.c")
set_source_files_properties(${_pw_session_lock_proto_c} PROPERTIES
    GENERATED TRUE
    SKIP_PRECOMPILE_HEADERS ON
    SKIP_UNITY_BUILD_INCLUSION ON
)
add_executable(test_sessionlockwindow
    test_sessionlockwindow.cpp
    ../src/qpa/sessionlockwindow.cpp
    ${_pw_session_lock_proto_c}
)
set_target_properties(test_sessionlockwindow PROPERTIES AUTOMOC ON)
target_compile_features(test_sessionlockwindow PRIVATE cxx_std_20)
target_include_directories(test_sessionlockwindow PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${_ps_gen_dir}
)
target_link_libraries(test_sessionlockwindow PRIVATE
    Qt6::Test
    Qt6::Gui
    Qt6::GuiPrivate
    Qt6::WaylandClientPrivate
    Wayland::Client
    PhosphorWayland::PhosphorWayland
)
if(PHOSPHOR_WAYLAND_HAS_COMMIT_SURFACE_ROLE)
    target_compile_definitions(test_sessionlockwindow PRIVATE PHOSPHOR_WAYLAND_HAS_COMMIT_SURFACE_ROLE=1)
endif()
add_dependencies(test_sessionlockwindow PhosphorWayland)
add_test(NAME test_sessionlockwindow COMMAND test_sessionlockwindow)
phosphor_apply_test_isolation(test_sessionlockwindow)
set_tests_properties(test_sessionlockwindow PROPERTIES LABELS "phosphorwayland")
phosphor_append_test_environment(test_sessionlockwindow "QT_QPA_PLATFORM=offscreen")

# The QPA plugin against a newer build of this library: links
# PhosphorWaylandGrownLayout (see ../CMakeLists.txt) in place of
# PhosphorWayland, so the plugin binds to that build when it loads.
add_executable(test_plugin_layout test_plugin_layout.cpp)
set_target_properties(test_plugin_layout PROPERTIES AUTOMOC ON)
target_link_libraries(test_plugin_layout PRIVATE Qt6::Test PhosphorWaylandGrownLayout)
target_compile_definitions(test_plugin_layout PRIVATE
    PHOSPHORWAYLAND_QPA_PLUGIN="$<TARGET_FILE:phosphorwayland-qpa>")
add_dependencies(test_plugin_layout phosphorwayland-qpa)
add_test(NAME test_plugin_layout COMMAND test_plugin_layout)
phosphor_apply_test_isolation(test_plugin_layout)
set_tests_properties(test_plugin_layout PROPERTIES LABELS "phosphorwayland")
