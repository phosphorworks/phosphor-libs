# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 REQUIRED COMPONENTS Test Network)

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
function(phosphoripc_add_test name)
    add_executable(${name} ${name}.cpp)
    # Each test is one source. In a unity build that source is an included
    # file, and GCC then warns (-Wsubobject-linkage) about a test class
    # whose lambda names a fixture of the anonymous namespace.
    set_target_properties(${name} PROPERTIES UNITY_BUILD OFF)
    # Qt6::Network comes with PhosphorIpc, which links it PUBLIC for
    # QLocalServer and QLocalSocket. The suites that use a socket need no
    # link of their own.
    target_link_libraries(${name}
        PRIVATE
            PhosphorIpc::PhosphorIpc
            Qt6::Test
    )
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    phosphor_apply_test_isolation(${name})
    # All suites are QTEST_GUILESS_MAIN (QCoreApplication) — no QPA platform
    # needed; even the engine test's QQmlEngine runs headless. TIMEOUT 30
    # caps ctest at 30s per binary so a hung socket test can't wedge CI.
    set_tests_properties(${name} PROPERTIES
        TIMEOUT 30
        LABELS "phosphoripc"
    )
endfunction()

phosphoripc_add_test(test_phosphor_ipc_protocol)
phosphoripc_add_test(test_phosphor_ipc_router)
phosphoripc_add_test(test_phosphor_ipc_schema)
phosphoripc_add_test(test_phosphor_ipc_errors)
phosphoripc_add_test(test_phosphor_ipc_access)
phosphoripc_add_test(test_phosphor_ipc_reconnect)
phosphoripc_add_test(test_phosphor_ipc_singleinstance)
phosphoripc_add_test(test_phosphor_ipc_tables)
phosphoripc_add_test(test_phosphor_ipc_e2e)
phosphoripc_add_test(test_phosphor_ipc_subscribe)
phosphoripc_add_test(test_phosphor_ipc_engine)
phosphoripc_add_test(test_phosphor_ipc_deferred)
phosphoripc_add_test(test_phosphor_ipc_client)
phosphoripc_add_test(test_phosphor_ipc_descriptors)
target_link_libraries(test_phosphor_ipc_descriptors PRIVATE ${CMAKE_DL_LIBS})

# The Phosphor.Ipc QML module, linked as an application links it. That is
# the static module and the plugin that qt_add_qml_module makes for it.
phosphoripc_add_test(test_phosphor_ipc_qmlmodule)
target_link_libraries(test_phosphor_ipc_qmlmodule
    PRIVATE
        PhosphorIpc::PhosphorIpcQml
        PhosphorIpcQmlplugin
)

# A program with PhosphorIpcCore alone. The test checks that the process loads
# no QML, and the firewall that the link closure reaches none.
add_executable(test_phosphor_ipc_core test_phosphor_ipc_core.cpp)
set_target_properties(test_phosphor_ipc_core PROPERTIES UNITY_BUILD OFF)
target_link_libraries(test_phosphor_ipc_core PRIVATE PhosphorIpc::PhosphorIpcCore Qt6::Test)
add_test(NAME test_phosphor_ipc_core COMMAND test_phosphor_ipc_core WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
phosphor_apply_test_isolation(test_phosphor_ipc_core)
set_tests_properties(test_phosphor_ipc_core PROPERTIES TIMEOUT 30 LABELS "phosphoripc")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorLinkFirewall.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorLinkFirewall.cmake)
    phosphor_link_firewall(ipc-core-qml
        TARGETS PhosphorIpcCore PhosphorIpcCli test_phosphor_ipc_core
        FORBID "^Qt6?::(Qml|Quick)(Private)?$"
        REASON "The core and the command-line client are for programs without a QML engine. IpcTarget, \
IpcEngine and the conversion of JavaScript values belong to PhosphorIpc."
    )
endif()

phosphoripc_add_test(test_phosphor_ipc_umask)
# The umask test defines umask() to count the calls. Exported (with default
# visibility in the source), it is the one that the dynamic linker binds for
# libPhosphorIpcCore too, which a definition that stays inside the executable
# is not.
set_target_properties(test_phosphor_ipc_umask PROPERTIES ENABLE_EXPORTS ON)

# This one defines geteuid() in the same way.
phosphoripc_add_test(test_phosphor_ipc_otheruser)
set_target_properties(test_phosphor_ipc_otheruser PROPERTIES ENABLE_EXPORTS ON)
target_link_libraries(test_phosphor_ipc_otheruser PRIVATE PhosphorIpc::PhosphorIpcCli)

phosphoripc_add_test(test_phosphor_ipc_hang)
target_link_libraries(test_phosphor_ipc_hang PRIVATE PhosphorIpc::PhosphorIpcCli)
# It waits for limits of 5 seconds, about 40 seconds in total.
set_tests_properties(test_phosphor_ipc_hang PROPERTIES TIMEOUT 90)

# The command-line client runs as a child process, as an app's program
# runs, against the router of the test.
add_executable(phosphor_ipc_cli_fixture phosphor_ipc_cli_fixture.cpp)
target_link_libraries(phosphor_ipc_cli_fixture PRIVATE PhosphorIpc::PhosphorIpcCli)
# The test also calls runCommand() in its own process.
phosphoripc_add_test(test_phosphor_ipc_cli)
target_compile_definitions(test_phosphor_ipc_cli
    PRIVATE PHOSPHOR_IPC_CLI_FIXTURE="$<TARGET_FILE:phosphor_ipc_cli_fixture>"
)
add_dependencies(test_phosphor_ipc_cli phosphor_ipc_cli_fixture)
target_link_libraries(test_phosphor_ipc_cli PRIVATE PhosphorIpc::PhosphorIpcCli)
# More than 100 runs of the fixture, which a sanitizer makes slow, and about
# 40 seconds of time limits.
set_tests_properties(test_phosphor_ipc_cli PROPERTIES TIMEOUT 240)

# The help and the completion of the same program, also in the shells that
# are installed.
phosphoripc_add_test(test_phosphor_ipc_cli_help)
target_compile_definitions(test_phosphor_ipc_cli_help
    PRIVATE PHOSPHOR_IPC_CLI_FIXTURE="$<TARGET_FILE:phosphor_ipc_cli_fixture>"
)
add_dependencies(test_phosphor_ipc_cli_help phosphor_ipc_cli_fixture)
target_link_libraries(test_phosphor_ipc_cli_help PRIVATE PhosphorIpc::PhosphorIpcCli)
set_tests_properties(test_phosphor_ipc_cli_help PROPERTIES TIMEOUT 180)

# The build tool that makes the reference page and the man page of a program.
phosphoripc_add_test(test_phosphor_ipc_reference)
target_compile_definitions(test_phosphor_ipc_reference
    PRIVATE PHOSPHOR_IPC_REFERENCE_TOOL="$<TARGET_FILE:phosphor-ipc-reference>"
)
add_dependencies(test_phosphor_ipc_reference phosphor-ipc-reference)
# About 60 runs of the tool and of groff, which a sanitizer makes slow.
set_tests_properties(test_phosphor_ipc_reference PROPERTIES TIMEOUT 120)

phosphoripc_add_test(test_phosphor_ipc_benchmark)
set_property(TEST test_phosphor_ipc_benchmark APPEND PROPERTY LABELS "bench")

phosphoripc_add_test(test_phosphor_ipc_dod)
target_link_libraries(test_phosphor_ipc_dod PRIVATE ${CMAKE_DL_LIBS})
