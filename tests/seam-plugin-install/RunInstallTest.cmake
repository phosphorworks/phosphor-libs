# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# cmake -P script of the test phosphor_libs_seam_plugin_install (CMakeLists.txt
# beside it gives the variables). It fails at the first step that fails.

function(run_step name)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name} failed (${result}):\n${output}")
    endif()
    message(STATUS "${name}: done")
    set(step_output "${output}" PARENT_SCOPE)
endfunction()

set(destdir "${PHOSPHOR_WORK_DIR}/destdir")
set(prefix "${destdir}${PHOSPHOR_INSTALL_PREFIX}")
file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")

# 1. Install this build, for the consumer's find_package.
set(ENV{DESTDIR} "${destdir}")
run_step("install phosphor-libs" ${CMAKE_COMMAND} --install "${PHOSPHOR_BUILD_DIR}")
unset(ENV{DESTDIR})

string(REGEX MATCH "^([0-9]+)\\.([0-9]+)" _ "${PHOSPHOR_REPOSITORY_VERSION}")
set(phosphor_major_minor "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}")
set(phosphor_stamp "${PHOSPHOR_REPOSITORY} ${phosphor_major_minor}+${PHOSPHOR_REPOSITORY_DIGEST}")
set(consumer_prefix "/opt/seam-plugin-consumer")

# The consumer's programs run with no display and no session bus: nothing
# here may reach the user's session.
set(ENV{QT_QPA_PLATFORM} "offscreen")
set(ENV{DBUS_SESSION_BUS_ADDRESS} "unix:path=${PHOSPHOR_WORK_DIR}/no-bus")

foreach(mode IN ITEMS developer embedded)
    set(build "${PHOSPHOR_WORK_DIR}/${mode}-build")
    set(consumer_destdir "${PHOSPHOR_WORK_DIR}/${mode}-destdir")
    set(embed OFF)
    if(mode STREQUAL "embedded")
        set(embed ON)
    endif()

    # 2. Configure, build and install the consumer.
    run_step("${mode}: configure the consumer" ${CMAKE_COMMAND}
        -S "${PHOSPHOR_CONSUMER_DIR}" -B "${build}"
        -G "${PHOSPHOR_GENERATOR}"
        "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_MAKE_PROGRAM}"
        "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
        "-DCMAKE_CXX_FLAGS=${PHOSPHOR_CXX_FLAGS}"
        "-DCMAKE_BUILD_TYPE=${PHOSPHOR_BUILD_TYPE}"
        "-DCMAKE_PREFIX_PATH=${prefix}"
        "-DCMAKE_INSTALL_PREFIX=${consumer_prefix}"
        "-DPHOSPHOR_EXPECTED_PREFIX=${prefix}"
        "-DSEAM_CONSUMER_EMBED=${embed}"
        -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF)
    run_step("${mode}: build the consumer" ${CMAKE_COMMAND} --build "${build}")
    set(ENV{DESTDIR} "${consumer_destdir}")
    run_step("${mode}: install the consumer" ${CMAKE_COMMAND} --install "${build}")
    unset(ENV{DESTDIR})

    # The directories the consumer's configure chose (consumer/CMakeLists.txt).
    include("${build}/seam-dirs.cmake")
    set(plugin_dir "${consumer_destdir}${consumer_prefix}/${SEAM_PLUGIN_DIR}")
    set(plugin "${plugin_dir}/example_seam_plugin.so")
    set(library_dir "${consumer_destdir}${consumer_prefix}/${SEAM_LIBRARY_DIR}")
    if(NOT SEAM_PLUGIN_DIR MATCHES "/phosphor-works/example-seam$")
        message(FATAL_ERROR "${mode}: the plugin directory ${SEAM_PLUGIN_DIR} is not <Qt plugin dir>/phosphor-works/example-seam")
    endif()
    if(NOT EXISTS "${plugin}")
        message(FATAL_ERROR "${mode}: the plugin is not installed at ${plugin}")
    endif()
    if(NOT EXISTS "${library_dir}/libseam_consumer_core.so")
        message(FATAL_ERROR "${mode}: the consumer's library is not installed in ${library_dir}")
    endif()

    # The notice of a static library goes with the program that has its code. An
    # embedded install has only the notices of what the app links.
    set(license_dir "${consumer_destdir}${consumer_prefix}/${SEAM_LICENSE_DIR}")
    if(NOT EXISTS "${license_dir}/LICENSE.SeamStatic")
        message(FATAL_ERROR "${mode}: the notice of the static library is not installed in ${license_dir}")
    endif()
    if(embed AND EXISTS "${license_dir}/LICENSE.SeamUnused")
        message(FATAL_ERROR "${mode}: the notice of a library that nothing links is in ${license_dir}")
    endif()

    # 3. The run path: one $ORIGIN entry that reaches the library directory.
    run_step("${mode}: read the plugin's dynamic section" "${PHOSPHOR_READELF}" -d "${plugin}")
    if(NOT step_output MATCHES "\\(RUNPATH\\)[^\n]*\\[([^]\n]*)\\]")
        message(FATAL_ERROR "${mode}: the plugin has no RUNPATH:\n${step_output}")
    endif()
    set(runpath "${CMAKE_MATCH_1}")
    if(NOT runpath MATCHES "^\\$ORIGIN(/[^:]*)?$")
        message(FATAL_ERROR "${mode}: the RUNPATH \"${runpath}\" is not one path relative to $ORIGIN")
    endif()
    string(REPLACE "$ORIGIN" "${plugin_dir}" resolved "${runpath}")
    file(REAL_PATH "${resolved}" resolved)
    file(REAL_PATH "${library_dir}" expected)
    if(NOT resolved STREQUAL expected)
        message(FATAL_ERROR "${mode}: the RUNPATH \"${runpath}\" reaches ${resolved}, not ${expected}")
    endif()
    message(STATUS "${mode}: RUNPATH ${runpath}")

    # 4. The ABI stamp: the consumer's repository, and phosphor-libs from the
    #    installed package's exported target properties.
    set(consumer_stamp "SeamPluginConsumer 4.5+${SEAM_CONSUMER_DIGEST}")
    set(consumer_note "SeamPluginConsumer 4.5.6+${SEAM_CONSUMER_DIGEST}")
    run_step("${mode}: read the plugin's metadata" "${build}/print_seam_abi" "${plugin}")
    string(STRIP "${step_output}" abi)
    set(expected_abi "${phosphor_stamp}\n${consumer_stamp}")
    if(NOT abi STREQUAL expected_abi)
        message(FATAL_ERROR "${mode}: the plugin's \"Abi\" is\n${abi}\nnot\n${expected_abi}")
    endif()

    # 5. The installed ABI manifest matches the runtime stamp and ELF note.
    set(manifest_path "${consumer_destdir}${consumer_prefix}/${SEAM_MANIFEST_DIR}/phosphor-abi-manifest.txt")
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "${mode}: the ABI manifest is not installed at ${manifest_path}")
    endif()
    file(READ "${manifest_path}" manifest_text)
    set(expected_manifest
        "${PHOSPHOR_REPOSITORY} ${phosphor_major_minor} ${PHOSPHOR_REPOSITORY_DIGEST}\nSeamPluginConsumer 4.5 ${SEAM_CONSUMER_DIGEST}\n")
    if(NOT manifest_text STREQUAL expected_manifest)
        message(FATAL_ERROR "${mode}: the ABI manifest is\n${manifest_text}\nnot\n${expected_manifest}")
    endif()
    # REPOSITORIES leaves out the repository that only the plugin brings.
    file(READ "${consumer_destdir}${consumer_prefix}/${SEAM_MANIFEST_DIR}/host-abi.txt" host_manifest_text)
    set(expected_host_manifest "${PHOSPHOR_REPOSITORY} ${phosphor_major_minor} ${PHOSPHOR_REPOSITORY_DIGEST}\n")
    if(NOT host_manifest_text STREQUAL expected_host_manifest)
        message(FATAL_ERROR
            "${mode}: the ABI manifest of one repository is\n${host_manifest_text}\nnot\n${expected_host_manifest}")
    endif()

    # 6. The repository note of the consumer's installed library.
    run_step("${mode}: read the library's notes" "${PHOSPHOR_READELF}" -n "${library_dir}/libseam_consumer_core.so")
    string(HEX "${consumer_note}" note_hex)
    string(REGEX REPLACE "(..)" "\\1 " note_bytes "${note_hex}")
    string(STRIP "${note_bytes}" note_bytes)
    if(NOT step_output MATCHES "phosphor-works" OR NOT step_output MATCHES "${note_bytes}")
        message(FATAL_ERROR "${mode}: the library has no repository note \"${consumer_note}\":\n${step_output}")
    endif()
endforeach()

# The installed tree is large: keep it only when a step failed.
file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
