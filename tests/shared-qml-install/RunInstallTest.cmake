# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# cmake -P script of the tests phosphor_libs_shared_qml_install_<mode>
# (CMakeLists.txt beside it gives the variables). PHOSPHOR_MODE is developer,
# embedded or unknown. It fails at the first step that fails.

function(run_step name)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name} failed (${result}):\n${output}")
    endif()
    message(STATUS "${name}: done")
    set(step_output "${output}" PARENT_SCOPE)
endfunction()

set(build "${PHOSPHOR_WORK_DIR}/build")
set(destdir "${PHOSPHOR_WORK_DIR}/destdir")
set(prefix "/opt/fixture")
file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")

set(configure_args
    -S "${PHOSPHOR_FIXTURE_DIR}" -B "${build}"
    -G "${PHOSPHOR_GENERATOR}"
    "-DCMAKE_MAKE_PROGRAM=${PHOSPHOR_MAKE_PROGRAM}"
    "-DCMAKE_CXX_COMPILER=${PHOSPHOR_CXX_COMPILER}"
    "-DCMAKE_BUILD_TYPE=${PHOSPHOR_BUILD_TYPE}"
    "-DCMAKE_INSTALL_PREFIX=${prefix}"
    -DCMAKE_INSTALL_LIBDIR=lib
    "-DPHOSPHOR_LIBS_CMAKE_DIR=${PHOSPHOR_LIBS_CMAKE_DIR}"
    "-DFIXTURE_MODE=${PHOSPHOR_MODE}")

# The unknown case: the app names a QML module that nothing installs.
if(PHOSPHOR_MODE STREQUAL "unknown")
    execute_process(COMMAND ${CMAKE_COMMAND} ${configure_args}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    # CMake wraps the lines of an error message.
    string(REGEX REPLACE "[ \n]+" " " output_flat "${output}")
    if(result EQUAL 0 OR NOT output_flat MATCHES "names the QML module Fixture\\.Missing, but no library")
        message(FATAL_ERROR "the configure did not refuse the unknown QML module (${result}):\n${output}")
    endif()
    file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
    return()
endif()

run_step("configure" ${CMAKE_COMMAND} ${configure_args})
run_step("build" ${CMAKE_COMMAND} --build "${build}")
set(ENV{DESTDIR} "${destdir}")
run_step("install" ${CMAKE_COMMAND} --install "${build}")
unset(ENV{DESTDIR})

set(root "${destdir}${prefix}")
if(PHOSPHOR_MODE STREQUAL "embedded")
    set(libdir "${root}/lib/phosphor-works/fixture")
    set(module_dir "${libdir}/qml/Fixture/Module")
    set(rpath "$ORIGIN/../../..")
    set(qml_files)
else()
    set(libdir "${root}/lib")
    set(module_dir "${root}/lib/qt6/qml/Fixture/Module")
    set(rpath "$ORIGIN/../../../..")
    # For qmllint and qmlls. The embedded install leaves them out.
    set(qml_files "${module_dir}/Probe.qml" "${module_dir}/Inner.qml" "${module_dir}/sub/data.js")
endif()

# 1. Each file in its place, and nothing of the module elsewhere.
foreach(file IN ITEMS
        "${libdir}/libFixtureQml.so.0"
        "${module_dir}/libFixtureQmlplugin.so"
        "${module_dir}/qmldir"
        "${module_dir}/FixtureQml.qmltypes"
        ${qml_files})
    if(NOT EXISTS "${file}")
        file(GLOB_RECURSE installed RELATIVE "${destdir}" "${destdir}/*")
        message(FATAL_ERROR "${file} is not installed. The install holds:\n${installed}")
    endif()
endforeach()
file(GLOB_RECURSE plugins "${destdir}/*libFixtureQmlplugin.so")
list(LENGTH plugins count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "the plugin is installed ${count} times: ${plugins}")
endif()
if(EXISTS "${module_dir}/parts")
    message(FATAL_ERROR "a QML file is installed at its source path, not at the path of its alias")
endif()
if(NOT qml_files)
    file(GLOB_RECURSE probes "${destdir}/*.qml" "${destdir}/*.js")
    if(probes)
        message(FATAL_ERROR "the embedded install holds QML files: ${probes}")
    endif()
endif()
file(GLOB_RECURSE backing "${destdir}/*libFixtureQml.so*")
foreach(file IN LISTS backing)
    cmake_path(GET file PARENT_PATH file_dir)
    cmake_path(COMPARE "${file_dir}" EQUAL "${libdir}" in_libdir)
    if(NOT in_libdir)
        message(FATAL_ERROR "the backing library is also installed outside ${libdir}: ${file}")
    endif()
endforeach()

# 2. The plugin's run path reaches the backing library.
find_program(READELF readelf REQUIRED)
run_step("readelf" ${READELF} -d "${module_dir}/libFixtureQmlplugin.so")
# A toolchain can add its own entries after it (the linker wrapper of Nix adds
# the store paths of the dependencies), so the first entry is checked.
string(REGEX MATCH "R(UN)?PATH[^\n]*\\[([^]\n]*)\\]" _match "${step_output}")
string(REPLACE ":" ";" run_path "${CMAKE_MATCH_2}")
list(GET run_path 0 first_entry)
if(NOT first_entry STREQUAL rpath)
    message(FATAL_ERROR "the plugin's run path is \"${CMAKE_MATCH_2}\", expected \"${rpath}\" first:\n${step_output}")
endif()

# 3. The program loads the module from the import directory. It sets the
#    module's state through the backing library, and the QML engine reads it:
#    one copy.
set(ENV{QT_QPA_PLATFORM} "offscreen")
set(ENV{DBUS_SESSION_BUS_ADDRESS} "unix:path=${PHOSPHOR_WORK_DIR}/no-bus")
unset(ENV{QML_IMPORT_PATH})
unset(ENV{QML2_IMPORT_PATH})
unset(ENV{LD_LIBRARY_PATH})
run_step("run the program" "${root}/bin/fixture_host" "${module_dir}/../..")
if(NOT step_output MATCHES "answer 42")
    message(FATAL_ERROR "the program did not read the state through the module:\n${step_output}")
endif()

# 4. A program that links no part of the module gets its types only from the
#    plugin, so the engine must find and load it.
run_step("run the loader" "${root}/bin/fixture_loader" "${module_dir}/../..")
if(NOT step_output MATCHES "answer 0")
    message(FATAL_ERROR "the program did not load the module's plugin:\n${step_output}")
endif()

file(REMOVE_RECURSE "${PHOSPHOR_WORK_DIR}")
