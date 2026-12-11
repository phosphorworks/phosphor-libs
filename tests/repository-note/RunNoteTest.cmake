# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# cmake -P script of the test phosphor_libs_repository_note (CMakeLists.txt
# beside it gives the variables). It fails at the first step that fails.

function(run_step name)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name} failed (${result}):\n${output}")
    endif()
    message(STATUS "${name}: done")
    set(step_output "${output}" PARENT_SCOPE)
endfunction()

function(check_note when)
    run_step("read the notes ${when}" "${PHOSPHOR_READELF}" -n "${build}/libnote_consumer.so")
    # readelf prints the text of the note as hex bytes.
    string(HEX "phosphor_note_consumer 0.4.0" note_hex)
    string(REGEX REPLACE "(..)" "\\1 " note_bytes "${note_hex}")
    string(STRIP "${note_bytes}" note_bytes)
    # The owner column, then the type 1 and the text.
    if(NOT step_output MATCHES "\n +phosphor-works +0x" OR NOT step_output MATCHES "${note_bytes}")
        message(FATAL_ERROR "The library has no repository note ${when}:\n${step_output}")
    endif()
endfunction()

if(NOT PHOSPHOR_NINJA)
    message(STATUS "Ninja is not installed, so the test is skipped")
    # The SKIP_RETURN_CODE of the test.
    cmake_language(EXIT 77)
endif()

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
set(build "${PHOSPHOR_WORK_DIR}/build")
run_step("configure the project" ${CMAKE_COMMAND} -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}"
    -G Ninja
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_NINJA}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}")
run_step("build the project" ${CMAKE_COMMAND} --build "${build}")
check_note("after the first build")

# A clean removes what the build made. The configure makes the note source,
# so the next build still needs it.
run_step("clean the build" ${CMAKE_COMMAND} --build "${build}" --target clean)
run_step("build the project after the clean" ${CMAKE_COMMAND} --build "${build}")
check_note("after the clean")
