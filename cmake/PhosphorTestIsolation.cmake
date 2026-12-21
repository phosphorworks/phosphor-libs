# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# One place to apply the isolations that nearly every test needs: to a test of
# a target (phosphor_apply_test_isolation), to a test whose command is a script
# (phosphor_apply_command_test_isolation), and to each GoogleTest case that
# CTest discovers (phosphor_gtest_discover_tests).
# phosphor_check_test_isolation() at the end of a root CMakeLists.txt stops the
# configure when a test of the tree runs without them.
#
# LGPL-2.1-or-later: every consumer is an
# `LGPL` library's own test tree, and CLAUDE.md's test-license split exists so a
# library's build tree is not tainted with GPL.
#
# This exists because the same block used to be hand-copied into each library's
# test wrapper, and the copies diverged: one tree had the D-Bus launcher, four
# sibling wrappers in the SAME file did not, and none of the library trees had
# the XDG sandbox at all — while the comment in the one that did called the
# isolation a repo-wide invariant.
#
#   * D-Bus: without a private bus, a test that touches D-Bus reaches the real
#     session bus and ACTIVATES the installed daemon, which then holds the
#     test's stdout pipe open and hangs ctest after the test itself passed. The
#     config declares no service directories, so activation is impossible.
#
#   * XDG: without a sandbox, anything that resolves a config or data path
#     writes into the developer's real ~/.config and ~/.local/share.
#
#   * HOME: QStandardPaths::setTestModeEnabled(true) ignores XDG_*_HOME and
#     writes to $HOME/.qttest. Without a HOME of its own, every test that uses
#     the test mode shares the developer's real ~/.qttest, and two such tests
#     that run at the same time can delete each other's files.
#
#   * The appearance socket: a test that loads the design tokens follows the
#     colors of the desktop shell of the developer. That shell serves the
#     socket `phosphor-appearance` of phosphor-ipc in the real
#     XDG_RUNTIME_DIR, so the colors of the test depend on the wallpaper of
#     the machine. PHOSPHOR_APPEARANCE_SOCKET names a path in the XDG
#     sandbox, where no shell listens. A test that needs a shell sets the
#     variable itself, to a short path: the path in the sandbox can be longer
#     than a socket address allows.
#
# They are cheap and none has a downside for a test that needs none, so
# they are applied unconditionally rather than per-target. `dbus-run-session`
# and CMake >= 3.29 (for TEST_LAUNCHER) are optional: without them tests run on
# whatever bus the environment provides, which is the pre-isolation status quo.

find_program(_phosphor_dbus_run_session dbus-run-session)

# Beside this module rather than in an app's test tree, so an LGPL library test
# tree does not reach into a GPL app test tree for it. (The conf file is LGPL for the
# same reason.)
#
# HOW CALLERS REACH IT, which is not uniform and must not be assumed to be.
#
# The library test trees walk up relatively, behind an EXISTS guard:
# `${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake`. That
# resolves from the repo root in-tree AND from a standalone configure of the
# library, and the guard covers a genuine extracted subtree where the repo-root
# module is not present at all. Each falls back to a stand-in that no-ops the
# isolation helper and reproduces the environment helper verbatim, which
# UN-ISOLATES rather than breaks: the real function sets only TEST_LAUNCHER and the
# per-target XDG environment.
#
# THREE dot-dots, one per level of libs/<lib>/tests. When these libraries lived
# in an app under a <tier>/ directory the walk had four, and a tier reorg
# once left 46 of them at three, so they resolved to the wrong cmake/, the guard
# failed, and those suites silently ran un-isolated while CI stayed green —
# which is exactly how a stand-in that keeps the tests passing hides itself.
# Count the levels against the caller before adding another.
#
# An app that builds this tree as a subproject reaches the module
# through PHOSPHOR_LIBS_CMAKE_DIR, which the top-level CMakeLists.txt sets, and
# includes it unguarded from its own test trees.
# CACHE INTERNAL so the global functions below read a well-defined value from
# any directory scope, not whatever directory happened to include the module.
set(_phosphor_test_session_bus_conf "${CMAKE_CURRENT_LIST_DIR}/test-session-bus.conf" CACHE INTERNAL "")

# The private session bus of the test isolation, as the TEST_LAUNCHER of
# <target>. gtest_discover_tests() reads the property when it is called, so set
# it before that call.
function(_phosphor_set_test_launcher _target)
    if(_phosphor_dbus_run_session AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.29
       AND EXISTS "${_phosphor_test_session_bus_conf}")
        set_target_properties(${_target} PROPERTIES
            TEST_LAUNCHER
            "${_phosphor_dbus_run_session};--config-file=${_phosphor_test_session_bus_conf};--")
    elseif(NOT _phosphor_isolation_warned)
        # CACHE INTERNAL persists across configures, so this warns once per
        # build tree ever (until the cache is cleared), not once per target.
        set(_phosphor_isolation_warned TRUE CACHE INTERNAL "")
        message(STATUS "PhosphorTestIsolation: dbus-run-session, CMake >= 3.29, or the test bus config is "
                       "unavailable — tests will use the ambient session bus")
    endif()
endfunction()

# The XDG sandbox (test-xdg/<xdg-key>) with the appearance socket of the test,
# the HOME (test-home/<test>) and the default timeout of the registered test
# <test>.
function(_phosphor_isolate_test_environment _test_name _xdg_key)
    # Per-key subdirectories, so a test that leaves state behind cannot
    # affect the next one and a parallel ctest run cannot interleave writes.
    #
    # CREATED at configure time. `QStandardPaths::writableLocation` does not
    # mkpath, so a test that writes without its own `QDir::mkpath` would fail
    # against a root that does not exist.
    set(_xdg "${CMAKE_BINARY_DIR}/test-xdg/${_xdg_key}")
    file(MAKE_DIRECTORY "${_xdg}/config" "${_xdg}/data" "${_xdg}/state" "${_xdg}/cache")

    # APPEND, and every caller must APPEND too. A plain
    # `set_tests_properties(... PROPERTIES ENVIRONMENT ...)` anywhere after this
    # call REPLACES the whole list rather than adding to it, which is how the
    # first version of this helper ended up setting four variables that never
    # reached a single test. `phosphor_append_test_environment` below exists so
    # a caller cannot get that wrong.
    set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT
        "XDG_CONFIG_HOME=${_xdg}/config"
        "XDG_DATA_HOME=${_xdg}/data"
        "XDG_STATE_HOME=${_xdg}/state"
        "XDG_CACHE_HOME=${_xdg}/cache"
        "PHOSPHOR_APPEARANCE_SOCKET=${_xdg}/phosphor-appearance.sock")

    # A HOME for each test, in the build tree, for the test mode of
    # QStandardPaths (see the top of this file). Keyed on the test name, not the
    # target, so two tests of one target do not share it. CREATED at configure
    # time, because QDir::homePath() does not create it.
    set(_home "${CMAKE_BINARY_DIR}/test-home/${_test_name}")
    file(MAKE_DIRECTORY "${_home}")
    set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT "HOME=${_home}")

    # A hung test wedging the whole ctest run is this module's founding
    # premise, so give every isolated test a default timeout. Any TIMEOUT
    # already set before this call wins — INCLUDING an explicit 0, which
    # means "no timeout" and must be honored, not overwritten. Test against
    # NOTFOUND rather than a plain falsiness check, because CMake's `if(NOT
    # "0")` is true and would clobber that deliberate opt-out. A test that
    # instead wants to override the default sets its own TIMEOUT AFTER this
    # call, which simply wins by being set last.
    get_test_property(${_test_name} TIMEOUT _phosphor_existing_timeout)
    if(_phosphor_existing_timeout MATCHES "NOTFOUND")
        set_tests_properties(${_test_name} PROPERTIES TIMEOUT 120)
    endif()
endfunction()

# Apply the standard test isolation to an already-registered test.
#
#   phosphor_apply_test_isolation(<target> [<test-name>])
#
# Call AFTER add_test(). <test-name> defaults to <target>, which is the case for
# almost every caller; pass it explicitly when a tree registers its test under a
# name that is not the target name (e.g. a namespaced `Foo::Bar`). The two are
# genuinely different things — TEST_LAUNCHER is a TARGET property while ENVIRONMENT
# is a TEST property — and conflating them silently applied half the isolation.
function(phosphor_apply_test_isolation _target)
    if(NOT TARGET ${_target})
        message(FATAL_ERROR "phosphor_apply_test_isolation: '${_target}' is not a target")
    endif()
    set(_test_name "${_target}")
    if(ARGC GREATER 1)
        set(_test_name "${ARGV1}")
    endif()

    _phosphor_set_test_launcher(${_target})
    # The XDG sandbox is keyed on the target, the HOME on the test.
    _phosphor_isolate_test_environment(${_test_name} ${_target})
endfunction()

# Apply the XDG sandbox, the appearance socket, the HOME and the default timeout
# to registered tests whose command is not a target by name: a script, a shell command, or a
# program given as $<TARGET_FILE:...>. Such a test gets no TEST_LAUNCHER,
# because CTest uses that property only for a command that names a target.
#
#   phosphor_apply_command_test_isolation(<test>...)
#
# Call AFTER add_test(), in the directory of the test. The XDG sandbox is
# keyed on the test name.
function(phosphor_apply_command_test_isolation)
    foreach(_pacti_test IN LISTS ARGN)
        _phosphor_isolate_test_environment(${_pacti_test} ${_pacti_test})
    endforeach()
endfunction()

# gtest_discover_tests() with the test isolation for each test that it finds.
#
#   phosphor_gtest_discover_tests(<target> [<gtest_discover_tests() option>...])
#
# The options go to gtest_discover_tests() unchanged. The discovered tests
# exist only when CTest runs, so phosphor_apply_test_isolation() cannot reach
# them. This function sets the private-bus TEST_LAUNCHER of <target> before the
# discovery, which then runs each test through it. It also adds a CTest include
# file after the one of the discovery. That file gives each discovered test its
# own XDG sandbox (test-xdg/<test>) with an appearance socket in it, and HOME
# (test-home/<test>), and creates them.
# The cases of one target run as separate processes at the same time, so they
# do not share a sandbox. The variables go in ENVIRONMENT_MODIFICATION, because
# a CTest include file cannot append to ENVIRONMENT. ENVIRONMENT in PROPERTIES
# stays as it is. ENVIRONMENT_MODIFICATION in PROPERTIES is refused, because
# the include file replaces it. A test without TIMEOUT in PROPERTIES gets 120
# seconds.
#
# gtest_discover_tests() leaves out of its TEST_LIST a test whose name has a
# square bracket, so such a test gets no isolation. Do not use square brackets
# in test names.
function(phosphor_gtest_discover_tests _target)
    if(NOT TARGET ${_target})
        message(FATAL_ERROR "phosphor_gtest_discover_tests: '${_target}' is not a target")
    endif()
    # The keywords of gtest_discover_tests(), so that a value of PROPERTIES
    # does not take the options that follow it.
    cmake_parse_arguments(_pgdt "NO_PRETTY_TYPES;NO_PRETTY_VALUES"
        "TEST_PREFIX;TEST_SUFFIX;TEST_FILTER;WORKING_DIRECTORY;TEST_LIST;DISCOVERY_TIMEOUT;XML_OUTPUT_DIR;DISCOVERY_MODE"
        "EXTRA_ARGS;DISCOVERY_EXTRA_ARGS;PROPERTIES" ${ARGN})
    set(_pgdt_list_var "${_target}_TESTS")
    if(_pgdt_TEST_LIST)
        set(_pgdt_list_var "${_pgdt_TEST_LIST}")
    endif()
    # A property name, not a value: no value of a property is either word.
    if("ENVIRONMENT_MODIFICATION" IN_LIST _pgdt_PROPERTIES)
        message(FATAL_ERROR "phosphor_gtest_discover_tests: '${_target}' sets ENVIRONMENT_MODIFICATION, "
                            "which the test isolation replaces. Use ENVIRONMENT.")
    endif()
    set(_pgdt_timeout_property " TIMEOUT 120")
    if("TIMEOUT" IN_LIST _pgdt_PROPERTIES)
        set(_pgdt_timeout_property "")
    endif()

    _phosphor_set_test_launcher(${_target})

    include(GoogleTest)
    get_property(_pgdt_before DIRECTORY PROPERTY TEST_INCLUDE_FILES)
    gtest_discover_tests(${_target} ${ARGN})
    get_property(_pgdt_after DIRECTORY PROPERTY TEST_INCLUDE_FILES)
    list(REMOVE_ITEM _pgdt_after ${_pgdt_before})

    set(_pgdt_include "${CMAKE_CURRENT_BINARY_DIR}/${_target}_phosphor_isolation.cmake")
    file(WRITE "${_pgdt_include}"
"# Written by phosphor_gtest_discover_tests() (PhosphorTestIsolation.cmake).
foreach(_phosphor_test IN LISTS ${_pgdt_list_var})
  set(_phosphor_xdg \"${CMAKE_BINARY_DIR}/test-xdg/\${_phosphor_test}\")
  set(_phosphor_home \"${CMAKE_BINARY_DIR}/test-home/\${_phosphor_test}\")
  file(MAKE_DIRECTORY \"\${_phosphor_xdg}/config\" \"\${_phosphor_xdg}/data\" \"\${_phosphor_xdg}/state\"
                      \"\${_phosphor_xdg}/cache\" \"\${_phosphor_home}\")
  set_tests_properties(\"\${_phosphor_test}\" PROPERTIES${_pgdt_timeout_property} ENVIRONMENT_MODIFICATION
    \"XDG_CONFIG_HOME=set:\${_phosphor_xdg}/config;XDG_DATA_HOME=set:\${_phosphor_xdg}/data;XDG_STATE_HOME=set:\${_phosphor_xdg}/state;XDG_CACHE_HOME=set:\${_phosphor_xdg}/cache;PHOSPHOR_APPEARANCE_SOCKET=set:\${_phosphor_xdg}/phosphor-appearance.sock;HOME=set:\${_phosphor_home}\")
endforeach()
")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_pgdt_include}")
    # phosphor_check_test_isolation() accepts these include files only.
    set_property(GLOBAL APPEND PROPERTY _PHOSPHOR_ISOLATED_TEST_INCLUDE_FILES ${_pgdt_after} "${_pgdt_include}")
endfunction()

# (A phosphor_pin_xdg_data_dirs helper used to live here for tests that SCAN
# for packs via XDG_DATA_DIRS. It never gained a caller — no current test
# resolves packs through XDG_DATA_DIRS, and the one site that wanted the pin
# (the shader_validate trio) shares a single command target the helper's
# target-keyed sandbox cannot express — so it was deleted rather than kept as
# dead API. Re-derive it keyed on an explicit sandbox name if a real caller
# appears.)

# Add per-test environment variables WITHOUT clobbering what
# `phosphor_apply_test_isolation` set. Use this instead of
# `set_tests_properties(... PROPERTIES ENVIRONMENT ...)`, which is a SET.
#
# The parameter is a ctest TEST NAME, not a target name — it feeds
# `set_property(TEST ...)`. Those differ wherever `add_test(NAME x COMMAND y)`
# uses x != y, and conflating them is what silently applied half the isolation
# the first time round.
function(phosphor_append_test_environment _test_name)
    set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT ${ARGN})
endfunction()

# Apply the isolation and the offscreen platform to EVERY test registered in the
# calling directory so far.
#
# This sweep existed as a verbatim copy in an app's test tree and again in
# phosphor-shell/tests. The two copies of a part that must not drift had
# already begun to diverge, so it lives here once instead.
#
# Call it LAST in a tests CMakeLists: it reads the directory's TESTS property,
# so a test registered after the call is not covered.
function(phosphor_apply_directory_test_isolation)
    get_property(_pdti_tests DIRECTORY . PROPERTY TESTS)
    foreach(_pdti_test IN LISTS _pdti_tests)
        # These directories register with NAME == target; the guard keeps a
        # future non-target entry from breaking the configure.
        if(TARGET ${_pdti_test})
            phosphor_apply_test_isolation(${_pdti_test})
            # APPEND, never PROPERTIES ENVIRONMENT: a plain set would replace
            # the sandbox the helper just installed.
            phosphor_append_test_environment(${_pdti_test} "QT_QPA_PLATFORM=offscreen")
        endif()
    endforeach()
endfunction()

# Stop the configure when a test of this project runs without the isolation.
#
#   phosphor_check_test_isolation([EXCLUDE <test>...])
#
# Every test needs the XDG sandbox, the appearance socket and a HOME of its own
# in its ENVIRONMENT. A test whose name is a target also needs the private-bus
# launcher, when dbus-run-session and CMake >= 3.29 are present. EXCLUDE names
# the tests that are not Qt programs, such as a Python script or a check that a
# tool of another project runs. ECM's appstreamtest, which only validates a
# metadata file, is always excluded. The function walks every directory of the
# project, but not the trees of the dependencies under .cache/, so a tests folder that
# forgets the isolation, or a SET of ENVIRONMENT that replaces it, fails here.
# A CTest include file adds tests only when CTest runs, so the configure cannot
# see them. Each include file of a directory must come from
# phosphor_gtest_discover_tests(): a plain gtest_discover_tests() fails here.
# Call it last in the root CMakeLists.txt, after every test is registered.
function(phosphor_check_test_isolation)
    cmake_parse_arguments(_pcti "" "" "EXCLUDE" ${ARGN})
    list(APPEND _pcti_EXCLUDE appstreamtest)
    get_property(_pcti_isolated_includes GLOBAL PROPERTY _PHOSPHOR_ISOLATED_TEST_INCLUDE_FILES)
    set(_pcti_dirs "${PROJECT_SOURCE_DIR}")
    set(_pcti_bad "")
    while(_pcti_dirs)
        list(POP_FRONT _pcti_dirs _pcti_dir)
        get_property(_pcti_subdirs DIRECTORY "${_pcti_dir}" PROPERTY SUBDIRECTORIES)
        foreach(_pcti_sub IN LISTS _pcti_subdirs)
            string(FIND "${_pcti_sub}" "${PROJECT_SOURCE_DIR}/.cache/" _pcti_in_cache)
            cmake_path(IS_PREFIX PROJECT_SOURCE_DIR "${_pcti_sub}" _pcti_ours)
            if(_pcti_ours AND _pcti_in_cache EQUAL -1)
                list(APPEND _pcti_dirs "${_pcti_sub}")
            endif()
        endforeach()
        get_property(_pcti_includes DIRECTORY "${_pcti_dir}" PROPERTY TEST_INCLUDE_FILES)
        foreach(_pcti_include IN LISTS _pcti_includes)
            if(NOT _pcti_include IN_LIST _pcti_isolated_includes)
                list(APPEND _pcti_bad "the tests of ${_pcti_include} (not from phosphor_gtest_discover_tests())")
            endif()
        endforeach()
        get_property(_pcti_tests DIRECTORY "${_pcti_dir}" PROPERTY TESTS)
        foreach(_pcti_test IN LISTS _pcti_tests)
            if(_pcti_test IN_LIST _pcti_EXCLUDE)
                continue()
            endif()
            get_property(_pcti_env TEST ${_pcti_test} DIRECTORY "${_pcti_dir}" PROPERTY ENVIRONMENT)
            if(NOT _pcti_env MATCHES "XDG_CONFIG_HOME=")
                list(APPEND _pcti_bad "${_pcti_test} (no XDG sandbox)")
                continue()
            endif()
            if(NOT _pcti_env MATCHES "(^|;)HOME=")
                list(APPEND _pcti_bad "${_pcti_test} (no HOME of its own)")
                continue()
            endif()
            if(NOT _pcti_env MATCHES "(^|;)PHOSPHOR_APPEARANCE_SOCKET=")
                list(APPEND _pcti_bad "${_pcti_test} (no appearance socket of its own: it follows the desktop shell)")
                continue()
            endif()
            if(_phosphor_dbus_run_session AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.29
               AND TARGET ${_pcti_test})
                get_target_property(_pcti_launcher ${_pcti_test} TEST_LAUNCHER)
                if(NOT _pcti_launcher)
                    list(APPEND _pcti_bad "${_pcti_test} (no TEST_LAUNCHER)")
                endif()
            endif()
        endforeach()
    endwhile()
    if(_pcti_bad)
        list(JOIN _pcti_bad "\n  " _pcti_list)
        message(FATAL_ERROR "These tests run without the test isolation. Apply phosphor_apply_test_isolation(), "
                            "phosphor_apply_directory_test_isolation() or "
                            "phosphor_apply_command_test_isolation() to each one, and discover GoogleTest "
                            "tests with phosphor_gtest_discover_tests():\n  ${_pcti_list}")
    endif()
endfunction()
