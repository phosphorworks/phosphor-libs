# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The project of the test phosphor_libs_gtest_isolation. fake_gtest answers
# the discovery as a GoogleTest program does, so no GoogleTest is needed.
cmake_minimum_required(VERSION 3.29)
project(phosphor_gtest_isolation_consumer LANGUAGES CXX)
enable_testing()
include("${PHOSPHOR_MODULE}")

add_executable(fake_gtest fake_gtest.cpp)
add_executable(fake_gtest_timeout fake_gtest.cpp)
if(PLAIN_DISCOVERY)
    include(GoogleTest)
    gtest_discover_tests(fake_gtest DISCOVERY_MODE PRE_TEST)
else()
    # ENVIRONMENT of the caller stays beside the isolation.
    phosphor_gtest_discover_tests(fake_gtest DISCOVERY_MODE PRE_TEST
        PROPERTIES ENVIRONMENT "PHOSPHOR_KEPT=1")
    # A TIMEOUT of the caller, and a TEST_LIST of another name.
    phosphor_gtest_discover_tests(fake_gtest_timeout DISCOVERY_MODE PRE_TEST TEST_PREFIX "Timeout."
        TEST_LIST timeout_tests PROPERTIES TIMEOUT 30 ENVIRONMENT "PHOSPHOR_KEPT=1")
endif()
if(SANDBOX_BY_HAND)
    # What a tree with an isolation of its own sets: every variable but the
    # appearance socket.
    add_test(NAME by_hand COMMAND fake_gtest --gtest_filter=by_hand)
    set_tests_properties(by_hand PROPERTIES ENVIRONMENT
        "XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/by-hand/config;HOME=${CMAKE_BINARY_DIR}/by-hand")
endif()
phosphor_check_test_isolation()
