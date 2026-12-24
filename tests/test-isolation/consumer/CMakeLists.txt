# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The project of the test phosphor_libs_gtest_isolation. fake_gtest answers
# the discovery as a GoogleTest program does, so no GoogleTest is needed.
cmake_minimum_required(VERSION 3.29)
project(phosphor_gtest_isolation_consumer LANGUAGES CXX)
enable_testing()
include("${PHOSPHOR_MODULE}")

# The folder of data that a test names, beside the build.
set(own_data "${CMAKE_CURRENT_BINARY_DIR}/own-data")
file(MAKE_DIRECTORY "${own_data}")

add_executable(fake_gtest fake_gtest.cpp)
add_executable(fake_gtest_timeout fake_gtest.cpp)
if(PLAIN_DISCOVERY)
    include(GoogleTest)
    gtest_discover_tests(fake_gtest DISCOVERY_MODE PRE_TEST)
else()
    # ENVIRONMENT of the caller stays beside the isolation.
    phosphor_gtest_discover_tests(fake_gtest SOCKET_VARIABLES EXAMPLE_HOST_SOCKET DISCOVERY_MODE PRE_TEST
        PROPERTIES ENVIRONMENT "PHOSPHOR_KEPT=1")
    # A TIMEOUT of the caller, a TEST_LIST of another name, and DATA_DIRS and
    # SOCKET_VARIABLES between the options of gtest_discover_tests().
    phosphor_gtest_discover_tests(fake_gtest_timeout DISCOVERY_MODE PRE_TEST DATA_DIRS "${own_data}"
        SOCKET_VARIABLES EXAMPLE_HOST_SOCKET TEST_PREFIX "Timeout." TEST_LIST timeout_tests
        EXTRA_ARGS --data-dir "${own_data}" PROPERTIES TIMEOUT 30 ENVIRONMENT "PHOSPHOR_KEPT=1")
endif()

# A test of a target, with a folder of data, and a test of a command.
add_executable(fake_plain fake_gtest.cpp)
add_test(NAME fake_plain COMMAND fake_plain --check fake_plain --data-dir "${own_data}")
phosphor_apply_test_isolation(fake_plain SOCKET_VARIABLES EXAMPLE_HOST_SOCKET)
phosphor_add_test_data_dirs(fake_plain "${own_data}")
# A second isolation, as the sweep of phosphor_apply_directory_test_isolation()
# gives, keeps the folder of data and the socket.
phosphor_apply_test_isolation(fake_plain)
phosphor_append_test_environment(fake_plain "PHOSPHOR_KEPT=1")
# Its folder of data comes before the isolation.
add_test(NAME fake_command COMMAND $<TARGET_FILE:fake_plain> --check fake_command --data-dir "${own_data}")
phosphor_add_test_data_dirs(fake_command "${own_data}")
phosphor_apply_command_test_isolation(fake_command SOCKET_VARIABLES EXAMPLE_HOST_SOCKET)
phosphor_append_test_environment(fake_command "PHOSPHOR_KEPT=1")
# A directory that isolates all of its tests at once.
add_subdirectory(sweep)
# The cases that stop the configure (RunIsolationTest.cmake, step 4).
if(BAD_CASE STREQUAL "environment")
    # XDG_DATA_DIRS of the caller, which replaces the one of the isolation.
    phosphor_append_test_environment(fake_command "XDG_DATA_DIRS=${own_data}")
elseif(BAD_CASE STREQUAL "modification")
    set_property(TEST fake_command APPEND PROPERTY ENVIRONMENT_MODIFICATION "XDG_DATA_DIRS=reset:")
elseif(BAD_CASE STREQUAL "gtest_environment")
    add_executable(fake_gtest_bad fake_gtest.cpp)
    phosphor_gtest_discover_tests(fake_gtest_bad DISCOVERY_MODE PRE_TEST
        PROPERTIES ENVIRONMENT "XDG_DATA_DIRS=${own_data}")
elseif(BAD_CASE STREQUAL "relative")
    add_executable(fake_gtest_bad fake_gtest.cpp)
    phosphor_gtest_discover_tests(fake_gtest_bad DISCOVERY_MODE PRE_TEST DATA_DIRS own-data)
elseif(BAD_CASE STREQUAL "launcher")
    # A test of a target without the launcher, and a check that needs one.
    add_executable(fake_no_launcher fake_gtest.cpp)
    add_test(NAME fake_no_launcher COMMAND fake_no_launcher --check fake_no_launcher)
    phosphor_apply_command_test_isolation(fake_no_launcher SOCKET_VARIABLES EXAMPLE_HOST_SOCKET)
elseif(BAD_CASE STREQUAL "socket")
    # A test without the socket variable that the check asks for.
    add_test(NAME fake_no_socket COMMAND $<TARGET_FILE:fake_plain> --check fake_no_socket)
    phosphor_apply_command_test_isolation(fake_no_socket)
elseif(BAD_CASE STREQUAL "gtest_socket")
    # The same for discovered tests.
    add_executable(fake_gtest_bad fake_gtest.cpp)
    phosphor_gtest_discover_tests(fake_gtest_bad DISCOVERY_MODE PRE_TEST)
elseif(BAD_CASE STREQUAL "socket_name")
    phosphor_apply_test_isolation(fake_plain SOCKET_VARIABLES example-host)
elseif(BAD_CASE STREQUAL "swept")
    # XDG_DATA_DIRS of the caller before a second isolation, which would drop it.
    phosphor_append_test_environment(fake_plain "XDG_DATA_DIRS=${own_data}")
    phosphor_apply_test_isolation(fake_plain)
elseif(BAD_CASE STREQUAL "unisolated")
    add_test(NAME fake_unisolated COMMAND fake_plain --check fake_unisolated)
    phosphor_add_test_data_dirs(fake_unisolated "${own_data}")
endif()
if(SANDBOX_BY_HAND)
    # What a tree with an isolation of its own sets: every variable but the
    # socket of the placement interface.
    add_test(NAME by_hand COMMAND fake_gtest --gtest_filter=by_hand)
    set_tests_properties(by_hand PROPERTIES ENVIRONMENT
        "XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/by-hand/config;HOME=${CMAKE_BINARY_DIR}/by-hand;PHOSPHOR_APPEARANCE_SOCKET=/x")
endif()
set(check_options "")
if(NO_LAUNCHER_CASE)
    # The same test, and a check without the launcher rule (RunIsolationTest.cmake, step 5).
    add_executable(fake_no_launcher fake_gtest.cpp)
    add_test(NAME fake_no_launcher COMMAND fake_no_launcher --check fake_no_launcher)
    phosphor_apply_command_test_isolation(fake_no_launcher SOCKET_VARIABLES EXAMPLE_HOST_SOCKET)
    set(check_options NO_LAUNCHER)
endif()
phosphor_check_test_isolation(${check_options} SOCKET_VARIABLES EXAMPLE_HOST_SOCKET)
