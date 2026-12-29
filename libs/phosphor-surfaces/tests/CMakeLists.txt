# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 6.11 REQUIRED COMPONENTS Test)

# Shared test isolation: a private D-Bus session (so a test that touches D-Bus
# cannot activate the INSTALLED daemon, which then holds the test's stdout pipe
# open and hangs ctest after the test itself passed) plus a per-target XDG
# sandbox (so nothing writes into the developer's real ~/.config).
# CMAKE_CURRENT_LIST_DIR, not CMAKE_SOURCE_DIR: the latter is the repo root
# in-tree but this LIBRARY's directory in a standalone configure, so the include
# looked for libs/<lib>/cmake/PhosphorTestIsolation.cmake and hard-failed at
# generate time. The relative walk reaches the repo root from either. The EXISTS
# guard covers the remaining case, a genuine extracted `git subtree split` where
# the repo-root module is not in the subtree at all.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    # Stand-ins so the call sites below need no guard of their own.
    # phosphor_append_test_environment is reproduced EXACTLY, because it is
    # self-contained and because callers use it for things like
    # QT_QPA_PLATFORM=offscreen that the tests need to pass at all — a no-op
    # there would break them rather than merely un-isolate them. The isolation
    # helper degrades to nothing: its private D-Bus session and XDG sandbox need
    # module-level state that does not exist without the module.
    function(phosphor_apply_test_isolation _target)
    endfunction()
    function(phosphor_append_test_environment _test_name)
        set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT ${ARGN})
    endfunction()
endif()
add_executable(test_phosphorsurfaces
    test_phosphorsurfaces.cpp
)

target_link_libraries(test_phosphorsurfaces
    PRIVATE
        PhosphorSurfaces::PhosphorSurfaces
        Qt6::Test
        Qt6::Gui
)

add_test(NAME test_phosphorsurfaces COMMAND test_phosphorsurfaces)
phosphor_apply_test_isolation(test_phosphorsurfaces)
set_property(TEST test_phosphorsurfaces APPEND PROPERTY LABELS "phosphorsurfaces")
phosphor_append_test_environment(test_phosphorsurfaces "QT_QPA_PLATFORM=offscreen")

# shareGraphicsDevice renders real frames with the basic render loop and the
# Null graphics API, so it needs no GPU. It builds its surfaces with the mock
# transport and screen provider of phosphor-layer's tests, which are headers
# only. A tree without them (an extracted subtree of this library alone) skips
# the test rather than building it against a stand-in.
set(_phosphorsurfaces_layer_mocks "${CMAKE_CURRENT_LIST_DIR}/../../phosphor-layer/tests")
if(EXISTS "${_phosphorsurfaces_layer_mocks}/mocks/mocktransport.h")
    add_executable(test_shared_device
        test_shared_device.cpp
    )
    target_include_directories(test_shared_device PRIVATE "${_phosphorsurfaces_layer_mocks}")
    target_link_libraries(test_shared_device
        PRIVATE
            PhosphorSurfaces::PhosphorSurfaces
            PhosphorLayer::PhosphorLayer
            Qt6::Test
            Qt6::Gui
            Qt6::GuiPrivate
            Qt6::Quick
    )
    add_test(NAME test_shared_device COMMAND test_shared_device)
    phosphor_apply_test_isolation(test_shared_device)
    set_property(TEST test_shared_device APPEND PROPERTY LABELS "phosphorsurfaces")
    phosphor_append_test_environment(test_shared_device "QT_QPA_PLATFORM=offscreen")
endif()
