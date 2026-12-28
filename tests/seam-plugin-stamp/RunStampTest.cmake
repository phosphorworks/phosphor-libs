# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# cmake -P script of the test phosphor_libs_seam_plugin_stamp (CMakeLists.txt
# beside it gives the variables). It fails at the first step that fails.

function(run_step name)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name} failed (${result}):\n${output}")
    endif()
    message(STATUS "${name}: done")
    set(step_output "${output}" PARENT_SCOPE)
endfunction()

function(read_manifest_digest out when)
    file(READ "${build}/abi-manifest.txt" manifest_text)
    set(digest_len 0)
    if(manifest_text MATCHES "^SeamStampConsumer 1\\.2 ([0-9a-f]+)\n$")
        set(digest "${CMAKE_MATCH_1}")
        string(LENGTH "${digest}" digest_len)
    endif()
    if(NOT digest_len EQUAL 16)
        message(FATAL_ERROR "Unexpected ABI manifest ${when}:\n${manifest_text}")
    endif()
    set(${out} "${digest}" PARENT_SCOPE)
endfunction()

function(check_library_note when expected_digest)
    run_step("read library ELF note ${when}" "${PHOSPHOR_READELF}" -n "${build}/libs/core/libstamp_core.so")
    string(HEX "SeamStampConsumer 1.2.0+${expected_digest}" note_hex)
    string(REGEX REPLACE "(..)" "\\1 " note_bytes "${note_hex}")
    string(STRIP "${note_bytes}" note_bytes)
    if(NOT step_output MATCHES "\n +phosphor-works +0x" OR NOT step_output MATCHES "${note_bytes}")
        message(FATAL_ERROR "The library has no repository note with digest ${expected_digest} ${when}:\n${step_output}")
    endif()
endfunction()

function(check_plugin_stamps when expected_digest)
    set(expected_abi "SeamStampConsumer 1.2+${expected_digest}")
    foreach(plugin IN LISTS all_plugins)
        set(plugin_so "${build}/plugins/${plugin}.so")
        if(NOT EXISTS "${plugin_so}")
            message(FATAL_ERROR "Plugin ${plugin_so} does not exist ${when}")
        endif()
        run_step("read ${plugin} Abi ${when}" "${build}/print_abi" "${plugin_so}")
        string(STRIP "${step_output}" actual_abi)
        if(NOT actual_abi STREQUAL expected_abi)
            message(FATAL_ERROR "${plugin} has Abi \"${actual_abi}\" ${when}, expected \"${expected_abi}\"")
        endif()
    endforeach()
endfunction()

if(NOT PHOSPHOR_NINJA)
    message(STATUS "Ninja is not installed, so the test is skipped")
    cmake_language(EXIT 77)
endif()

set(all_plugins
    header_plugin
    unlisted_header_plugin
    cpp_plugin
    included_moc_plugin
    separate_inc_plugin
    dot_moc_plugin
    custom_autogen_plugin
)

set(autogen_timestamps
    "plugins/header_plugin_autogen/timestamp"
    "plugins/unlisted_header_plugin_autogen/timestamp"
    "plugins/cpp_plugin_autogen/timestamp"
    "plugins/included_moc_plugin_autogen/timestamp"
    "plugins/separate_inc_plugin_autogen/timestamp"
    "plugins/dot_moc_plugin_autogen/timestamp"
    "plugins/custom_autogen/timestamp"
)

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
set(src "${PHOSPHOR_WORK_DIR}/src")
set(build "${PHOSPHOR_WORK_DIR}/build")
file(COPY "${PHOSPHOR_CONSUMER_DIR}/" DESTINATION "${src}")

set(ENV{QT_QPA_PLATFORM} "offscreen")
set(ENV{DBUS_SESSION_BUS_ADDRESS} "unix:path=${PHOSPHOR_WORK_DIR}/no-bus")

# 1. Configure and build the initial tree.
run_step("configure initial build" ${CMAKE_COMMAND}
    -S "${src}" -B "${build}"
    -G Ninja
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_NINJA}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DCMAKE_CXX_FLAGS=${PHOSPHOR_CXX_FLAGS}"
    "-DCMAKE_BUILD_TYPE=${PHOSPHOR_BUILD_TYPE}"
    "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}")
run_step("build initial tree" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_1 "after initial build")
check_library_note("after initial build" "${digest_1}")
check_plugin_stamps("after initial build" "${digest_1}")

# 2. Edit only Unrelated.h, which no plugin includes. Run an incremental build
#    with no clean, no manual reconfigure and no autogen deletion.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(APPEND "${src}/libs/core/include/Unrelated.h" "\nint unrelatedSecond();\n")
run_step("incremental build after Unrelated.h edit" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_2 "after Unrelated.h edit")
if(digest_2 STREQUAL digest_1)
    message(FATAL_ERROR "Editing Unrelated.h did not change the ABI digest (${digest_1})")
endif()
check_library_note("after Unrelated.h edit" "${digest_2}")
check_plugin_stamps("after Unrelated.h edit" "${digest_2}")

# 3. Edit Unrelated.h again and run cmake configure TWICE before building.
#    The first configure writes the new stamp file and removes each timestamp.
#    The second configure sees the stamp file already matches, and each
#    timestamp must stay absent so the next build still re-runs AUTOMOC.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(APPEND "${src}/libs/core/include/Unrelated.h" "\nint unrelatedThird();\n")
run_step("first reconfigure after second Unrelated.h edit" ${CMAKE_COMMAND} -S "${src}" -B "${build}")
run_step("second reconfigure before build" ${CMAKE_COMMAND} -S "${src}" -B "${build}")
read_manifest_digest(digest_3 "after double reconfigure")
if(digest_3 STREQUAL digest_2 OR digest_3 STREQUAL digest_1)
    message(FATAL_ERROR "Second Unrelated.h edit did not produce a new ABI digest (${digest_3})")
endif()
foreach(ts IN LISTS autogen_timestamps)
    if(EXISTS "${build}/${ts}")
        message(FATAL_ERROR "Autogen timestamp ${ts} still exists after stamp change and double reconfigure")
    endif()
endforeach()
run_step("incremental build after double reconfigure" ${CMAKE_COMMAND} --build "${build}")
check_library_note("after double reconfigure" "${digest_3}")
check_plugin_stamps("after double reconfigure" "${digest_3}")

# 4. Simulate upgrading from a pre-digest stamp file and from a missing stamp
#    file. Only those two targets must have their AUTOMOC timestamp removed.
file(WRITE "${build}/plugins/header_plugin_phosphor_abi_stamp.txt" "SeamStampConsumer 1.2\n")
file(REMOVE "${build}/plugins/cpp_plugin_phosphor_abi_stamp.txt")
run_step("reconfigure after pre-digest and missing stamp files" ${CMAKE_COMMAND} -S "${src}" -B "${build}")
if(EXISTS "${build}/plugins/header_plugin_autogen/timestamp")
    message(FATAL_ERROR "Upgrading from a pre-digest stamp file did not remove header_plugin_autogen/timestamp")
endif()
if(EXISTS "${build}/plugins/cpp_plugin_autogen/timestamp")
    message(FATAL_ERROR "Recovering from a missing stamp file did not remove cpp_plugin_autogen/timestamp")
endif()
if(NOT EXISTS "${build}/plugins/unlisted_header_plugin_autogen/timestamp")
    message(FATAL_ERROR "Unchanged unlisted_header_plugin_autogen/timestamp was unexpectedly removed")
endif()
run_step("incremental build after stamp upgrade" ${CMAKE_COMMAND} --build "${build}")
check_plugin_stamps("after stamp upgrade" "${digest_3}")

# 5. Reconfigure and build with no further changes. All AUTOMOC timestamps
#    stay in place, Ninja does no work and plugin mtimes stay unchanged.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
foreach(plugin IN LISTS all_plugins)
    file(TIMESTAMP "${build}/plugins/${plugin}.so" "mtime_before_${plugin}" "%Y-%m-%dT%H:%M:%S")
endforeach()
run_step("no-op reconfigure" ${CMAKE_COMMAND} -S "${src}" -B "${build}")
foreach(ts IN LISTS autogen_timestamps)
    if(NOT EXISTS "${build}/${ts}")
        message(FATAL_ERROR "No-op reconfigure removed autogen timestamp ${ts}")
    endif()
endforeach()
run_step("no-op build" ${CMAKE_COMMAND} --build "${build}")
if(NOT step_output MATCHES "no work to do")
    message(FATAL_ERROR "No-op build rebuilt targets unexpectedly:\n${step_output}")
endif()
foreach(plugin IN LISTS all_plugins)
    file(TIMESTAMP "${build}/plugins/${plugin}.so" "mtime_after_${plugin}" "%Y-%m-%dT%H:%M:%S")
    if(NOT mtime_after_${plugin} STREQUAL mtime_before_${plugin})
        message(FATAL_ERROR "Plugin ${plugin}.so mtime changed on no-op build (${mtime_before_${plugin}} -> ${mtime_after_${plugin}})")
    endif()
endforeach()

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
