# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# cmake -P script of the test phosphor_libs_gtest_isolation (CMakeLists.txt
# beside it gives the variables). It fails at the first step that fails.

function(run_step name)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name} failed (${result}):\n${output}")
    endif()
    message(STATUS "${name}: done")
    set(step_output "${output}" PARENT_SCOPE)
endfunction()

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
# The system data folder of the configures: the vulkan folder of the platform,
# which each test gets, and the data that a package installed, which no test gets.
set(system_data "${PHOSPHOR_WORK_DIR}/system-data")
file(MAKE_DIRECTORY "${system_data}/vulkan/icd.d" "${system_data}/installed")
set(configure_args
    -G "${PHOSPHOR_GENERATOR}"
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_MAKE_PROGRAM}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DPHOSPHOR_MODULE=${PHOSPHOR_MODULE}")

# 1. With phosphor_gtest_discover_tests(): the configure passes the check, and
#    each discovered test sees its own HOME, XDG sandbox and XDG_DATA_DIRS
#    (fake_gtest.cpp). So do the test of a target and the test of a command.
set(build "${PHOSPHOR_WORK_DIR}/isolated")
run_step("configure the isolated project" ${CMAKE_COMMAND} -E env "XDG_DATA_DIRS=${system_data}"
    ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args})
if(step_output MATCHES "CMake Warning")
    message(FATAL_ERROR "The configure of the isolated project warns:\n${step_output}")
endif()
run_step("build the isolated project" ${CMAKE_COMMAND} --build "${build}")
run_step("run the tests" ${CMAKE_COMMAND} -E env --unset=HOME --unset=XDG_CONFIG_HOME --unset=XDG_DATA_DIRS
    "${PHOSPHOR_CTEST}" --test-dir "${build}" --output-on-failure --no-tests=error)
# Two cases, each of them twice (two targets), two plain tests, and the test of
# the directory sweep/: seven tests.
if(NOT step_output MATCHES "100% tests passed[^\n]* out of 7")
    message(FATAL_ERROR "The discovered tests did not all run:\n${step_output}")
endif()
# The default TIMEOUT, and the TIMEOUT of the caller, which the default does not replace.
run_step("list the discovered tests" "${PHOSPHOR_CTEST}" --test-dir "${build}" --show-only=json-v1)
string(JSON count LENGTH "${step_output}" tests)
math(EXPR last "${count} - 1")
foreach(index RANGE ${last})
    string(JSON name GET "${step_output}" tests ${index} name)
    set(timeout "")
    string(JSON properties GET "${step_output}" tests ${index} properties)
    string(JSON property_count LENGTH "${properties}")
    math(EXPR property_last "${property_count} - 1")
    foreach(property_index RANGE ${property_last})
        string(JSON property_name GET "${properties}" ${property_index} name)
        if(property_name STREQUAL "TIMEOUT")
            string(JSON timeout GET "${properties}" ${property_index} value)
        endif()
    endforeach()
    set(expected 120)
    if(name MATCHES "^Timeout\\.")
        set(expected 30)
    endif()
    if(NOT timeout EQUAL expected)
        message(FATAL_ERROR "${name} has the TIMEOUT '${timeout}', not ${expected}")
    endif()
endforeach()

# A configure with other system data folders: a first one with only the MIME
# database, then the one of the first configure. The links of the first
# configure that no longer fit go away.
set(mime_data "${PHOSPHOR_WORK_DIR}/mime-data")
file(MAKE_DIRECTORY "${mime_data}/mime")
run_step("configure again with other system data" ${CMAKE_COMMAND} -E env "XDG_DATA_DIRS=${mime_data}:${system_data}"
    ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args})
run_step("run the tests again" ${CMAKE_COMMAND} -E env --unset=HOME --unset=XDG_CONFIG_HOME --unset=XDG_DATA_DIRS
    "${PHOSPHOR_CTEST}" --test-dir "${build}" --output-on-failure --no-tests=error)
foreach(test IN ITEMS fake_plain Isolation.OwnHome)
    set(sandbox "${build}/test-xdg/${test}")
    if(EXISTS "${sandbox}/system-0/vulkan/icd.d" OR NOT IS_DIRECTORY "${sandbox}/system-0/mime"
       OR NOT IS_DIRECTORY "${sandbox}/system-1/vulkan/icd.d")
        message(FATAL_ERROR "The links of ${sandbox} do not follow the second configure")
    endif()
endforeach()

# 2. With a plain gtest_discover_tests(): the check stops the configure.
set(build "${PHOSPHOR_WORK_DIR}/plain")
execute_process(COMMAND ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args}
                        -DPLAIN_DISCOVERY=ON
                RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
if(result EQUAL 0 OR NOT output MATCHES "not from phosphor_gtest_discover_tests")
    message(FATAL_ERROR "The configure with a plain gtest_discover_tests() did not fail on the check:\n${output}")
endif()
message(STATUS "the check stops a plain gtest_discover_tests(): done")

# 3. With a test whose sandbox is made by hand, without the socket of the
#    placement interface: the check stops the configure. Such a test could
#    change the windows of the running session.
set(build "${PHOSPHOR_WORK_DIR}/byhand")
execute_process(COMMAND ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args}
                        -DSANDBOX_BY_HAND=ON
                RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
if(result EQUAL 0 OR NOT output MATCHES "by_hand \\(no PHOSPHOR_PLACEMENT_SOCKET, EXAMPLE_HOST_SOCKET: ")
    message(FATAL_ERROR "The configure with a sandbox made by hand did not fail on the check:\n${output}")
endif()
message(STATUS "the check stops a test with no socket of its own: done")

# 4. The configure stops on each misuse of XDG_DATA_DIRS: in the ENVIRONMENT or
#    the ENVIRONMENT_MODIFICATION of a test, in the ENVIRONMENT of discovered
#    tests or before a second isolation, a relative DATA_DIRS folder, and a test
#    with data folders but no isolation. The configure stops for a test of a
#    target without the launcher only where the isolation can give the
#    launcher.
find_program(dbus_run_session dbus-run-session)
set(launcher_case "")
if(dbus_run_session)
    set(launcher_case "launcher|fake_no_launcher \\(no TEST_LAUNCHER\\)")
endif()
foreach(bad_case IN ITEMS ${launcher_case}
        "environment|fake_command \\(XDG_DATA_DIRS not from the isolation"
        "modification|fake_command \\(XDG_DATA_DIRS not from the isolation"
        "gtest_environment|sets XDG_DATA_DIRS in ENVIRONMENT"
        "relative|is not an absolute path"
        "socket|fake_no_socket \\(no EXAMPLE_HOST_SOCKET: "
        "gtest_socket|fake_gtest_bad_phosphor_isolation.cmake \\(no EXAMPLE_HOST_SOCKET: "
        "socket_name|'example-host' is not the variable of a socket"
        "swept|The test 'fake_plain' sets XDG_DATA_DIRS in its ENVIRONMENT"
        "unisolated|fake_unisolated \\(no XDG sandbox\\)")
    string(REPLACE "|" ";" bad_case "${bad_case}")
    list(GET bad_case 0 name)
    list(GET bad_case 1 expected)
    set(build "${PHOSPHOR_WORK_DIR}/bad-${name}")
    execute_process(COMMAND ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args}
                            -DBAD_CASE=${name}
                    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    # CMake wraps the lines of a message.
    string(REGEX REPLACE "[ \n]+" " " flat_output "${output}")
    if(result EQUAL 0 OR NOT flat_output MATCHES "${expected}")
        message(FATAL_ERROR "The configure of the case ${name} did not stop with '${expected}':\n${output}")
    endif()
    message(STATUS "the configure stops the case ${name}: done")
endforeach()

# 5. With NO_LAUNCHER, the check accepts the test of a target without the launcher.
run_step("configure with NO_LAUNCHER" ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}"
    -B "${PHOSPHOR_WORK_DIR}/no-launcher" ${configure_args} -DNO_LAUNCHER_CASE=ON)

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
