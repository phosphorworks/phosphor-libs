# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# phosphor_link_firewall (cmake/PhosphorLinkFirewall.cmake) on a fixture: an
# app that adds a library tree the way CPM does, with its build directory
# below _deps. Each case configures the fixture with one link or include
# directory. A case that breaks a rule must fail with the firewall's message,
# and the clean case must configure. Each firewall of the fixture library runs
# in the cases that it is for (fixture/lib/CMakeLists.txt).

include("${PROJECT_SOURCE_DIR}/cmake/PhosphorTestIsolation.cmake")

set(_phosphor_link_firewall_cases
    # case                 expected output
    clean                  ""
    forbid_chain           "Firewall qml: fixture_engine reaches Fake::Qml, which matches the forbidden pattern.*fixture_engine -> fixture_bridge -> Fake::Qml"
    allow                  "Firewall allowed: fixture_engine reaches Fake::Other, which matches none of the allowed patterns"
    app_link               "Firewall no-app: fixture_engine reaches app_core, which is a target of the app"
    app_link_transitive    "Firewall no-app: fixture_engine reaches app_core, which is a target of the app.*fixture_engine -> fixture_bridge -> app_core"
    app_include            "Firewall no-app: fixture_engine compiles with the include directory .*/fixture/app-include, which is a directory of the app"
    app_include_inherited  "Firewall no-app: fixture_engine compiles with the include directory .*/fixture/app-include, which is a directory of the app"
    app_include_interface  "Firewall no-app: fixture_engine reaches fixture_bridge \\(fixture_engine -> fixture_bridge\\), which gives it the include directory .*/fixture/app-include"
    unmatched              "Firewall no-app: no target is named no_such_target"
)
while(_phosphor_link_firewall_cases)
    list(POP_FRONT _phosphor_link_firewall_cases _case _expected)
    set(_work "${CMAKE_CURRENT_BINARY_DIR}/work/${_case}")
    add_test(NAME phosphor_link_firewall_${_case}
        COMMAND ${CMAKE_COMMAND} -E env --unset=CMAKE_PREFIX_PATH
            ${CMAKE_COMMAND} --fresh -S "${CMAKE_CURRENT_SOURCE_DIR}/fixture" -B "${_work}" -G "${CMAKE_GENERATOR}"
            "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            "-DPHOSPHOR_LIBS_CMAKE_DIR=${PROJECT_SOURCE_DIR}/cmake"
            "-DFIXTURE_CASE=${_case}"
    )
    if(_expected)
        # CMake wraps the lines of an error message at a space.
        string(REPLACE " " "[ \n]+" _expected "${_expected}")
        set_tests_properties(phosphor_link_firewall_${_case} PROPERTIES PASS_REGULAR_EXPRESSION "${_expected}")
    else()
        set_tests_properties(phosphor_link_firewall_${_case} PROPERTIES FAIL_REGULAR_EXPRESSION "Firewall")
    endif()
    set_tests_properties(phosphor_link_firewall_${_case} PROPERTIES LABELS firewall)
    phosphor_apply_command_test_isolation(phosphor_link_firewall_${_case})
endwhile()
