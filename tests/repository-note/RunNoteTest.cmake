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

function(read_manifest_digest out when)
    file(READ "${build}/abi-manifest.txt" manifest_text)
    file(READ "${build}/abi-manifest-all.txt" manifest_all_text)
    if(NOT manifest_text STREQUAL manifest_all_text)
        message(FATAL_ERROR "abi-manifest.txt and abi-manifest-all.txt differ ${when}:\n${manifest_text}\nvs\n${manifest_all_text}")
    endif()
    set(digest_len 0)
    if(manifest_text MATCHES "^phosphor_note_consumer 0\\.4 ([0-9a-f]+)\n$")
        set(digest "${CMAKE_MATCH_1}")
        string(LENGTH "${digest}" digest_len)
    endif()
    if(NOT digest_len EQUAL 16)
        message(FATAL_ERROR "Unexpected ABI manifest ${when}:\n${manifest_text}")
    endif()
    set(${out} "${digest}" PARENT_SCOPE)
endfunction()

function(check_note when expected_digest)
    run_step("read the notes ${when}" "${PHOSPHOR_READELF}" -n "${build}/libnote_consumer.so")
    # readelf prints the text of the note as hex bytes.
    string(HEX "phosphor_note_consumer 0.4.0+${expected_digest}" note_hex)
    string(REGEX REPLACE "(..)" "\\1 " note_bytes "${note_hex}")
    string(STRIP "${note_bytes}" note_bytes)
    # The owner column, then the type 1 and the text.
    if(NOT step_output MATCHES "\n +phosphor-works +0x" OR NOT step_output MATCHES "${note_bytes}")
        message(FATAL_ERROR "The library has no repository note with digest ${expected_digest} ${when}:\n${step_output}")
    endif()
endfunction()

if(NOT PHOSPHOR_NINJA)
    message(STATUS "Ninja is not installed, so the test is skipped")
    # The SKIP_RETURN_CODE of the test.
    cmake_language(EXIT 77)
endif()

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
set(src "${PHOSPHOR_WORK_DIR}/src")
set(build "${PHOSPHOR_WORK_DIR}/build")
file(COPY "${PHOSPHOR_CONSUMER_DIR}/" DESTINATION "${src}")
file(READ "${src}/include/note_consumer.h" original_header)

run_step("configure the project" ${CMAKE_COMMAND} -S "${src}" -B "${build}"
    -G Ninja
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_NINJA}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}")
run_step("build the project" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_initial "after the first build")
check_note("after the first build" "${digest_initial}")

# A clean removes what the build made. The configure makes the note source,
# so the next build still needs it.
run_step("clean the build" ${CMAKE_COMMAND} --build "${build}" --target clean)
run_step("build the project after the clean" ${CMAKE_COMMAND} --build "${build}")
check_note("after the clean" "${digest_initial}")

# A .cpp-only edit keeps the public-header digest unchanged.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(WRITE "${src}/note_consumer.cpp"
    "// SPDX-FileCopyrightText: 2026 Phosphor Works Team\n"
    "// SPDX-License-Identifier: LGPL-2.1-or-later\n"
    "#include \"note_consumer.h\"\n"
    "int noteConsumerAnswer() { return 43; }\n")
run_step("build after .cpp edit" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_after_cpp "after .cpp edit")
if(NOT digest_after_cpp STREQUAL digest_initial)
    message(FATAL_ERROR "A .cpp-only edit changed the ABI digest from ${digest_initial} to ${digest_after_cpp}")
endif()
check_note("after .cpp edit" "${digest_initial}")

# Editing an existing public header automatically triggers reconfigure via
# CMAKE_CONFIGURE_DEPENDS and changes both the ELF note and the ABI manifest.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(WRITE "${src}/include/note_consumer.h"
    "${original_header}\nint noteConsumerExtra();\n")
run_step("build after public header edit" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_after_header_edit "after public header edit")
if(digest_after_header_edit STREQUAL digest_initial)
    message(FATAL_ERROR "Editing a public header did not change the ABI digest (${digest_initial})")
endif()
check_note("after public header edit" "${digest_after_header_edit}")

# Adding a new public header automatically triggers reconfigure via
# CONFIGURE_DEPENDS and changes the digest again.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(WRITE "${src}/include/extra.h"
    "// SPDX-FileCopyrightText: 2026 Phosphor Works Team\n"
    "// SPDX-License-Identifier: LGPL-2.1-or-later\n"
    "#pragma once\n"
    "struct ExtraAbi { int value = 0; };\n")
run_step("build after adding a public header" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_after_new_header "after adding a public header")
if(digest_after_new_header STREQUAL digest_after_header_edit OR digest_after_new_header STREQUAL digest_initial)
    message(FATAL_ERROR "Adding a public header did not change the ABI digest (${digest_after_new_header})")
endif()
check_note("after adding a public header" "${digest_after_new_header}")

# Restoring the original headers restores the exact original digest.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(REMOVE "${src}/include/extra.h")
file(WRITE "${src}/include/note_consumer.h" "${original_header}")
run_step("build after restoring public headers" ${CMAKE_COMMAND} --build "${build}")
read_manifest_digest(digest_restored "after restoring public headers")
if(NOT digest_restored STREQUAL digest_initial)
    message(FATAL_ERROR "Restoring public headers produced ${digest_restored}, expected ${digest_initial}")
endif()
check_note("after restoring public headers" "${digest_initial}")

# Hidden files under include/ (editor swap files, lock files) must not alter
# the public-header digest.
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1)
file(WRITE "${src}/include/.swap.h" "// transient editor file\n")
run_step("reconfigure with hidden file in include/" ${CMAKE_COMMAND} -S "${src}" -B "${build}")
read_manifest_digest(digest_with_hidden "with hidden file in include/")
if(NOT digest_with_hidden STREQUAL digest_initial)
    message(FATAL_ERROR "A hidden file in include/ changed the ABI digest from ${digest_initial} to ${digest_with_hidden}")
endif()
file(REMOVE "${src}/include/.swap.h")

# Configuring an identical tree at a different absolute path must produce the
# exact same digest (path-independent determinism).
set(src_other "${PHOSPHOR_WORK_DIR}/src-other")
set(build_other "${PHOSPHOR_WORK_DIR}/build-other")
file(COPY "${PHOSPHOR_CONSUMER_DIR}/" DESTINATION "${src_other}")
run_step("configure the second copy" ${CMAKE_COMMAND} -S "${src_other}" -B "${build_other}"
    -G Ninja
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_NINJA}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}")
file(READ "${build_other}/abi-manifest.txt" other_manifest)
if(NOT other_manifest STREQUAL "phosphor_note_consumer 0.4 ${digest_initial}\n")
    message(FATAL_ERROR "Second copy at ${src_other} produced:\n${other_manifest}\nexpected:\nphosphor_note_consumer 0.4 ${digest_initial}\n")
endif()

# REPOSITORIES keeps the named repository. A name that the manifest does not
# have, for example a wrong spelling, stops the configure.
run_step("configure with a known repository" ${CMAKE_COMMAND} -S "${src_other}" -B "${build_other}"
    -DNOTE_MANIFEST_REPOSITORIES=phosphor_note_consumer)
file(READ "${build_other}/abi-manifest-some.txt" some_manifest)
if(NOT some_manifest STREQUAL other_manifest)
    message(FATAL_ERROR "REPOSITORIES phosphor_note_consumer produced:\n${some_manifest}\nexpected:\n${other_manifest}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -S "${src_other}" -B "${build_other}"
    "-DNOTE_MANIFEST_REPOSITORIES=phosphor_note_consumer;UnknownRepository"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
if(result EQUAL 0 OR NOT output MATCHES "REPOSITORIES[ \n]+names[ \n]+UnknownRepository")
    message(FATAL_ERROR "An unknown name in REPOSITORIES did not stop the configure (${result}):\n${output}")
endif()
