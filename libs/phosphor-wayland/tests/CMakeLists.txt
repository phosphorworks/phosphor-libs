# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

# PhosphorWayland unit tests. Most tests run on the offscreen platform without a
# compositor. The tests that need one run an in-process libwayland server.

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

# phosphorwayland_add_test(<name> [<source>]): the source is <name>.cpp when it is not given.
function(phosphorwayland_add_test _name)
    set(_source ${ARGN})
    if(NOT _source)
        set(_source ${_name}.cpp)
    endif()
    add_executable(${_name} ${_source})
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

# Server code of the protocols that the tests below serve from an in-process
# libwayland server.
find_package(Wayland REQUIRED COMPONENTS Server)
set(_pw_test_gen_dir ${CMAKE_CURRENT_BINARY_DIR}/generated-protocols)
file(MAKE_DIRECTORY ${_pw_test_gen_dir})
function(phosphorwayland_test_server_protocol _name)
    add_custom_command(
        OUTPUT ${_pw_test_gen_dir}/${_name}-server-protocol.h
               ${_pw_test_gen_dir}/${_name}-protocol.c
        COMMAND ${WAYLAND_SCANNER} server-header
                ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/${_name}.xml
                ${_pw_test_gen_dir}/${_name}-server-protocol.h
        COMMAND ${WAYLAND_SCANNER} private-code
                ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/${_name}.xml
                ${_pw_test_gen_dir}/${_name}-protocol.c
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/${_name}.xml
        COMMENT "PhosphorWayland tests: generating ${_name} server code"
    )
    set_source_files_properties(${_pw_test_gen_dir}/${_name}-protocol.c PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON
        SKIP_UNITY_BUILD_INCLUSION ON
    )
endfunction()

# OutputPowerManager against an in-process libwayland server over a socket pair.
phosphorwayland_test_server_protocol(wlr-output-power-management-unstable-v1)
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

phosphorwayland_test_server_protocol(xdg-activation-v1)
phosphorwayland_test_server_protocol(ext-background-effect-v1)

# XdgActivation against an in-process libwayland server over a socket pair.
phosphorwayland_add_test(test_xdgactivation)
# Compiles xdgactivationstate.cpp directly as well, for the functions that
# follow Qt's display, because the library keeps its symbols hidden.
target_sources(test_xdgactivation PRIVATE
    FakeWaylandServer.h
    ../src/xdgactivationstate.cpp
    ${_pw_test_gen_dir}/xdg-activation-v1-server-protocol.h
    ${_pw_test_gen_dir}/xdg-activation-v1-protocol.c
)
target_include_directories(test_xdgactivation PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${_ps_gen_dir}
    ${_pw_test_gen_dir}
)
target_link_libraries(test_xdgactivation PRIVATE Wayland::Client Wayland::Server)
set_target_properties(test_xdgactivation PROPERTIES UNITY_BUILD OFF)
set_tests_properties(test_xdgactivation PROPERTIES TIMEOUT 30)

# The binding that BackgroundEffect owns, against an in-process libwayland
# server. Compiles backgroundeffectbinding.cpp directly because the library
# keeps its symbols hidden. The one protocol code file serves both ends.
add_executable(test_backgroundeffectbinding
    test_backgroundeffectbinding.cpp
    FakeWaylandServer.h
    ../src/backgroundeffectbinding.cpp
    ${_pw_test_gen_dir}/ext-background-effect-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-background-effect-v1-protocol.c
)
set_target_properties(test_backgroundeffectbinding PROPERTIES AUTOMOC ON UNITY_BUILD OFF)
target_compile_features(test_backgroundeffectbinding PRIVATE cxx_std_20)
target_include_directories(test_backgroundeffectbinding PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${_ps_gen_dir}
    ${_pw_test_gen_dir}
)
target_link_libraries(test_backgroundeffectbinding PRIVATE Qt6::Test Qt6::Core Wayland::Client Wayland::Server)
# The client header of the protocol comes from the library's generation step.
add_dependencies(test_backgroundeffectbinding PhosphorWayland)
add_test(NAME test_backgroundeffectbinding COMMAND test_backgroundeffectbinding)
phosphor_apply_test_isolation(test_backgroundeffectbinding)
set_tests_properties(test_backgroundeffectbinding PROPERTIES LABELS "phosphorwayland" TIMEOUT 30)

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

# The shell protocols of an in-process server for the tests of the QPA plugin.
phosphorwayland_test_server_protocol(ext-session-lock-v1)
phosphorwayland_test_server_protocol(wlr-layer-shell-unstable-v1)
add_library(phosphorwayland_test_surfaceoutput_server STATIC
    ${_pw_test_gen_dir}/ext-session-lock-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-session-lock-v1-protocol.c
    ${_pw_test_gen_dir}/wlr-layer-shell-unstable-v1-server-protocol.h
    ${_pw_test_gen_dir}/wlr-layer-shell-unstable-v1-protocol.c
    ../src/qpa/xdg_popup_stub.c
)
set_target_properties(phosphorwayland_test_surfaceoutput_server PROPERTIES UNITY_BUILD OFF AUTOMOC OFF)
target_include_directories(phosphorwayland_test_surfaceoutput_server PUBLIC ${_pw_test_gen_dir})
target_link_libraries(phosphorwayland_test_surfaceoutput_server PUBLIC Wayland::Server)

# ForeignToplevelManager with windows that are open before it exists, with the Wayland platform of Qt and the QPA plugin
# of this build against an in-process server. The program sets QT_QPA_PLATFORM itself.
phosphorwayland_test_server_protocol(wlr-foreign-toplevel-management-unstable-v1)
add_library(phosphorwayland_test_foreigntoplevel_server STATIC
    ${_pw_test_gen_dir}/wlr-foreign-toplevel-management-unstable-v1-server-protocol.h
    ${_pw_test_gen_dir}/wlr-foreign-toplevel-management-unstable-v1-protocol.c
)
set_target_properties(phosphorwayland_test_foreigntoplevel_server PROPERTIES UNITY_BUILD OFF AUTOMOC OFF)
target_include_directories(phosphorwayland_test_foreigntoplevel_server PUBLIC ${_pw_test_gen_dir})
target_link_libraries(phosphorwayland_test_foreigntoplevel_server PUBLIC Wayland::Server)

phosphorwayland_add_test(test_foreigntoplevel)
target_compile_definitions(test_foreigntoplevel PRIVATE
    PHOSPHORWAYLAND_QPA_PLUGIN="$<TARGET_FILE:phosphorwayland-qpa>")
target_link_libraries(test_foreigntoplevel
    PRIVATE
        phosphorwayland_test_foreigntoplevel_server
        phosphorwayland_test_surfaceoutput_server
        Wayland::Client
)
add_dependencies(test_foreigntoplevel phosphorwayland-qpa)
set_tests_properties(test_foreigntoplevel PROPERTIES TIMEOUT 60)

# The read thread of ClipboardDevice. The library does not export it, so the test builds its source.
phosphorwayland_add_test(test_clipboardpipereader)
target_sources(test_clipboardpipereader PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/clipboardpipereader.cpp)
target_include_directories(test_clipboardpipereader PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)

# ClipboardDevice with the Wayland platform of Qt and the QPA plugin of this build against an in-process server, which
# is the only clipboard of the test. The program sets QT_QPA_PLATFORM itself. One source file tests both protocols.
phosphorwayland_test_server_protocol(ext-data-control-v1)
phosphorwayland_test_server_protocol(wlr-data-control-unstable-v1)
add_library(phosphorwayland_test_clipboard_server STATIC
    ${_pw_test_gen_dir}/ext-data-control-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-data-control-v1-protocol.c
    ${_pw_test_gen_dir}/wlr-data-control-unstable-v1-server-protocol.h
    ${_pw_test_gen_dir}/wlr-data-control-unstable-v1-protocol.c
)
set_target_properties(phosphorwayland_test_clipboard_server PROPERTIES UNITY_BUILD OFF AUTOMOC OFF)
target_include_directories(phosphorwayland_test_clipboard_server PUBLIC ${_pw_test_gen_dir})
target_link_libraries(phosphorwayland_test_clipboard_server PUBLIC Wayland::Server)

phosphorwayland_add_test(test_clipboarddevice)
phosphorwayland_add_test(test_clipboarddevice_wlr test_clipboarddevice.cpp)
target_compile_definitions(test_clipboarddevice_wlr PRIVATE TEST_WLR_DATA_CONTROL)
# With the switch of Qt that makes its clipboard use the wlr-data-control of the server.
phosphorwayland_add_test(test_clipboarddevice_qt test_clipboarddevice.cpp)
target_compile_definitions(test_clipboarddevice_qt PRIVATE TEST_WLR_DATA_CONTROL TEST_QT_DATA_CONTROL)
foreach(_test test_clipboarddevice test_clipboarddevice_wlr test_clipboarddevice_qt)
    target_compile_definitions(${_test} PRIVATE
        PHOSPHORWAYLAND_QPA_PLUGIN="$<TARGET_FILE:phosphorwayland-qpa>")
    target_link_libraries(${_test}
        PRIVATE
            phosphorwayland_test_clipboard_server
            phosphorwayland_test_surfaceoutput_server
            Wayland::Client
            ${CMAKE_DL_LIBS}
    )
    add_dependencies(${_test} phosphorwayland-qpa)
    set_tests_properties(${_test} PROPERTIES TIMEOUT 60)
endforeach()
