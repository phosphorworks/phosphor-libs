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
set(configure_args
    -G "${PHOSPHOR_GENERATOR}"
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_MAKE_PROGRAM}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DPHOSPHOR_MODULE=${PHOSPHOR_MODULE}")

# 1. With phosphor_gtest_discover_tests(): the configure passes the check, and
#    each discovered test sees its own HOME and XDG sandbox (fake_gtest.cpp).
set(build "${PHOSPHOR_WORK_DIR}/isolated")
run_step("configure the isolated project" ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}"
    ${configure_args})
run_step("build the isolated project" ${CMAKE_COMMAND} --build "${build}")
run_step("run the discovered tests" ${CMAKE_COMMAND} -E env --unset=HOME --unset=XDG_CONFIG_HOME
    "${PHOSPHOR_CTEST}" --test-dir "${build}" --output-on-failure --no-tests=error)
# Two cases, each of them twice (two targets): four tests.
if(NOT step_output MATCHES "100% tests passed[^\n]* out of 4")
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

# 2. With a plain gtest_discover_tests(): the check stops the configure.
set(build "${PHOSPHOR_WORK_DIR}/plain")
execute_process(COMMAND ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args}
                        -DPLAIN_DISCOVERY=ON
                RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
if(result EQUAL 0 OR NOT output MATCHES "not from phosphor_gtest_discover_tests")
    message(FATAL_ERROR "The configure with a plain gtest_discover_tests() did not fail on the check:\n${output}")
endif()
message(STATUS "the check stops a plain gtest_discover_tests(): done")

# 3. With a test whose sandbox is made by hand, without the appearance socket:
#    the check stops the configure. Such a test would follow the desktop shell
#    of the machine.
set(build "${PHOSPHOR_WORK_DIR}/byhand")
execute_process(COMMAND ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}" ${configure_args}
                        -DSANDBOX_BY_HAND=ON
                RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
if(result EQUAL 0 OR NOT output MATCHES "by_hand \\(no appearance socket of its own")
    message(FATAL_ERROR "The configure with a sandbox made by hand did not fail on the check:\n${output}")
endif()
message(STATUS "the check stops a test with no appearance socket: done")

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
