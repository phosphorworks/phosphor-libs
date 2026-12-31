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
    target_compile_features(${_name} PRIVATE cxx_std_23)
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
phosphorwayland_test_server_protocol(ext-idle-notify-v1)
phosphorwayland_test_server_protocol(ext-foreign-toplevel-list-v1)
phosphorwayland_test_server_protocol(ext-image-capture-source-v1)
phosphorwayland_test_server_protocol(ext-image-copy-capture-v1)

add_library(phosphorwayland_test_capture_server STATIC
    ${_pw_test_gen_dir}/ext-foreign-toplevel-list-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-foreign-toplevel-list-v1-protocol.c
    ${_pw_test_gen_dir}/ext-image-capture-source-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-image-capture-source-v1-protocol.c
    ${_pw_test_gen_dir}/ext-image-copy-capture-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-image-copy-capture-v1-protocol.c
)
set_target_properties(phosphorwayland_test_capture_server PROPERTIES UNITY_BUILD OFF AUTOMOC OFF)
target_include_directories(phosphorwayland_test_capture_server PUBLIC ${_pw_test_gen_dir})
target_link_libraries(phosphorwayland_test_capture_server PUBLIC Wayland::Server)

phosphorwayland_add_test(test_extforeigntoplevellist)
target_link_libraries(test_extforeigntoplevellist
    PRIVATE
        phosphorwayland_test_capture_server
        Wayland::Client
)
set_tests_properties(test_extforeigntoplevellist PROPERTIES TIMEOUT 30)

phosphorwayland_add_test(test_extimagecopycapture)
target_link_libraries(test_extimagecopycapture
    PRIVATE
        phosphorwayland_test_capture_server
        Wayland::Client
)
set_tests_properties(test_extimagecopycapture PROPERTIES TIMEOUT 30)

# White-box disconnect tests for WaylandConnectionState::markClosed(). Compiles
# the capture sources directly because the library keeps internal symbols hidden.
add_executable(test_captureconnection
    test_captureconnection.cpp
    FakeWaylandServer.h
    ../include/PhosphorWayland/ExtForeignToplevelList.h
    ../include/PhosphorWayland/ExtImageCaptureSource.h
    ../include/PhosphorWayland/ExtImageCopyCapture.h
    ../src/waylandconnectionstate.cpp
    ../src/shmbuffer.cpp
    ../src/extforeigntoplevellist.cpp
    ../src/extimagecapturesource.cpp
    ../src/extimagecopycapture.cpp
)
set_target_properties(test_captureconnection PROPERTIES AUTOMOC ON UNITY_BUILD OFF)
target_compile_features(test_captureconnection PRIVATE cxx_std_23)
target_compile_definitions(test_captureconnection PRIVATE PHOSPHORWAYLAND_STATIC_DEFINE)
target_include_directories(test_captureconnection PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_BINARY_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${_ps_gen_dir}
    ${_pw_test_gen_dir}
)
target_link_libraries(test_captureconnection PRIVATE
    Qt6::Test
    Qt6::Gui
    Qt6::GuiPrivate
    Qt6::WaylandClientPrivate
    phosphorwayland_test_capture_server
    Wayland::Client
)
add_dependencies(test_captureconnection PhosphorWayland)
add_test(NAME test_captureconnection COMMAND test_captureconnection)
phosphor_apply_test_isolation(test_captureconnection)
set_tests_properties(test_captureconnection PROPERTIES LABELS "phosphorwayland" TIMEOUT 30)
phosphor_append_test_environment(test_captureconnection "QT_QPA_PLATFORM=offscreen")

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
target_compile_features(test_backgroundeffectbinding PRIVATE cxx_std_23)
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

# IdleNotifier and LayerShellIntegration ext_idle_notifier_v1 v1/v2 tests
# against an in-process libwayland server.
add_library(phosphorwayland_test_idlenotify_server STATIC
    ${_pw_test_gen_dir}/ext-idle-notify-v1-server-protocol.h
    ${_pw_test_gen_dir}/ext-idle-notify-v1-protocol.c
)
set_target_properties(phosphorwayland_test_idlenotify_server PROPERTIES UNITY_BUILD OFF AUTOMOC OFF)
target_include_directories(phosphorwayland_test_idlenotify_server PUBLIC ${_pw_test_gen_dir})
target_link_libraries(phosphorwayland_test_idlenotify_server PUBLIC Wayland::Server)

phosphorwayland_add_test(test_idlenotifier)
target_include_directories(test_idlenotifier PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${_ps_gen_dir}
)
target_link_libraries(test_idlenotifier
    PRIVATE
        Qt6::WaylandClientPrivate
        phosphorwayland_test_idlenotify_server
        Wayland::Client
)
set_target_properties(test_idlenotifier PROPERTIES UNITY_BUILD OFF)
set_tests_properties(test_idlenotifier PROPERTIES TIMEOUT 30)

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
target_compile_features(test_sessionlockwindow PRIVATE cxx_std_23)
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

# The output of each lock and layer surface, with the Wayland platform of Qt and the QPA plugin of this build against
# an in-process server. The program sets QT_QPA_PLATFORM itself.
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

phosphorwayland_add_test(test_surfaceoutput)
target_compile_definitions(test_surfaceoutput PRIVATE
    PHOSPHORWAYLAND_QPA_PLUGIN="$<TARGET_FILE:phosphorwayland-qpa>")
target_link_libraries(test_surfaceoutput
    PRIVATE
        phosphorwayland_test_surfaceoutput_server
        Wayland::Client
)
add_dependencies(test_surfaceoutput phosphorwayland-qpa)
set_tests_properties(test_surfaceoutput PROPERTIES TIMEOUT 60)

# The environment that a program gets from an app that registered the plugin. The test starts itself as that app, with
# the QPA plugin of this build against an in-process server, and sets QT_QPA_PLATFORM for it.
phosphorwayland_add_test(test_layershellpluginloader)
target_compile_definitions(test_layershellpluginloader PRIVATE
    PHOSPHORWAYLAND_QPA_PLUGIN="$<TARGET_FILE:phosphorwayland-qpa>")
target_link_libraries(test_layershellpluginloader
    PRIVATE
        phosphorwayland_test_surfaceoutput_server
        Wayland::Client
)
add_dependencies(test_layershellpluginloader phosphorwayland-qpa)
set_tests_properties(test_layershellpluginloader PROPERTIES TIMEOUT 60)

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

# DragOfferReader with the Wayland platform of Qt and the QPA plugin of this build against an in-process server, which
# plays the program that drags. The program sets QT_QPA_PLATFORM itself.
phosphorwayland_add_test(test_dragofferreader)
# The class as built for another version of Qt. It has another name there, because the library also has one.
phosphorwayland_add_test(test_dragofferreader_anotherqt test_dragofferreader.cpp)
target_sources(test_dragofferreader_anotherqt PRIVATE
    ../include/PhosphorWayland/DragOfferReader.h
    ../src/dragofferreader.cpp
    ../src/clipboardpipereader.cpp
)
target_compile_definitions(test_dragofferreader_anotherqt PRIVATE
    TEST_ANOTHER_QT
    PHOSPHORWAYLAND_DRAG_OFFER_QT_VERSION="6.0.1"
    DragOfferReader=DragOfferReaderOfAnotherQt)
set_target_properties(test_dragofferreader_anotherqt PROPERTIES UNITY_BUILD OFF)
foreach(_test test_dragofferreader test_dragofferreader_anotherqt)
    # For the header of the library that a private header of Qt needs.
    target_include_directories(${_test} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
    target_compile_definitions(${_test} PRIVATE
        PHOSPHORWAYLAND_QPA_PLUGIN="$<TARGET_FILE:phosphorwayland-qpa>")
    target_link_libraries(${_test}
        PRIVATE
            Qt6::WaylandClientPrivate
            phosphorwayland_test_surfaceoutput_server
            Wayland::Client
    )
    add_dependencies(${_test} phosphorwayland-qpa)
    set_tests_properties(${_test} PROPERTIES TIMEOUT 60)
endforeach()
