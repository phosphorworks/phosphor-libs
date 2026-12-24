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
#   * XDG_DATA_DIRS: when it is not set, Qt reads /usr/local/share and
#     /usr/share. A test then loads data that a package installed on the
#     developer's machine, such as scripted algorithms or shader packs, and
#     passes there but fails on a CI runner that has no such data. Each test
#     reads only the system data folders of its own sandbox (see the platform
#     data below) and the folders that it names with
#     phosphor_add_test_data_dirs() or the DATA_DIRS of
#     phosphor_gtest_discover_tests().
#
#   * HOME: QStandardPaths::setTestModeEnabled(true) ignores XDG_*_HOME and
#     writes to $HOME/.qttest. Without a HOME of its own, every test that uses
#     the test mode shares the developer's real ~/.qttest, and two such tests
#     that run at the same time can delete each other's files.
#
#   * The sockets of the running session. Each program of the suite serves a
#     socket of phosphor-ipc in the real XDG_RUNTIME_DIR, and a test must not
#     reach one. For each known socket, a variable names a path in the XDG
#     sandbox, where nothing listens. A test that needs a program sets the
#     variable itself, to a short path: the path in the sandbox can be longer
#     than a socket address allows. An app adds the variables of its own
#     sockets with SOCKET_VARIABLES.
#
#     PHOSPHOR_APPEARANCE_SOCKET: a test that loads the design tokens follows the
#     colors of the desktop shell of the developer. That shell serves the
#     socket `phosphor-appearance` of phosphor-ipc in the real
#     XDG_RUNTIME_DIR, so the colors of the test depend on the wallpaper of
#     the machine.
#
#     PHOSPHOR_PLACEMENT_SOCKET: a test that uses the placement interface
#     would change the windows of the developer.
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

# The platform data that a test can read from the system data folders. These
# are data of the platform, not of a package of the suite:
#
#   * mime: the shared MIME database. A Qt built without its own copy (the
#     mimetype_database feature is off, as in the Qt of Arch) finds MIME types
#     only through XDG_DATA_DIRS. Without it, QMimeDatabase knows no type.
#
#   * vulkan/icd.d and vulkan/explicit_layer.d: the Vulkan loader finds the
#     drivers and the layers that a program asks for (such as the validation
#     layer) only through XDG_DATA_DIRS (and /etc). Without the drivers, a test
#     that renders with Vulkan finds no device. The implicit layers, which a
#     package such as an overlay installs and which load into every program,
#     stay out.
#
# For each system data folder of the configure (XDG_DATA_DIRS, or
# /usr/local/share and /usr/share when it is not set) that has one of these
# folders, the sandbox of a test gets a folder system-<n> with a link to each
# of them. XDG_DATA_DIRS of the test lists these folders. When no system folder
# has any of them, it lists an empty system-0, because an empty XDG_DATA_DIRS
# means the defaults again.
set(_phosphor_tpd_names mime vulkan/icd.d vulkan/explicit_layer.d)
set(_phosphor_tpd_ambient "$ENV{XDG_DATA_DIRS}")
if(_phosphor_tpd_ambient STREQUAL "")
    set(_phosphor_tpd_ambient "/usr/local/share:/usr/share")
endif()
string(REPLACE ":" ";" _phosphor_tpd_ambient "${_phosphor_tpd_ambient}")
set(_phosphor_tpd_dirs "")
set(_phosphor_tpd_links "")
set(_phosphor_tpd_targets "")
set(_phosphor_tpd_index 0)
foreach(_phosphor_tpd_dir IN LISTS _phosphor_tpd_ambient)
    # A folder with a character that the CMake code of the links cannot hold
    # gives a test no data.
    if(NOT IS_ABSOLUTE "${_phosphor_tpd_dir}" OR _phosphor_tpd_dir MATCHES "[\"$\\]")
        continue()
    endif()
    set(_phosphor_tpd_used FALSE)
    foreach(_phosphor_tpd_name IN LISTS _phosphor_tpd_names)
        if(IS_DIRECTORY "${_phosphor_tpd_dir}/${_phosphor_tpd_name}")
            list(APPEND _phosphor_tpd_links "system-${_phosphor_tpd_index}/${_phosphor_tpd_name}")
            list(APPEND _phosphor_tpd_targets "${_phosphor_tpd_dir}/${_phosphor_tpd_name}")
            set(_phosphor_tpd_used TRUE)
        endif()
    endforeach()
    if(_phosphor_tpd_used)
        list(APPEND _phosphor_tpd_dirs "system-${_phosphor_tpd_index}")
        math(EXPR _phosphor_tpd_index "${_phosphor_tpd_index} + 1")
    endif()
endforeach()
if(NOT _phosphor_tpd_dirs)
    set(_phosphor_tpd_dirs "system-0")
endif()
# The folders of a sandbox (relative), and the links in them with their targets.
set(_phosphor_test_system_data_dirs "${_phosphor_tpd_dirs}" CACHE INTERNAL "")
set(_phosphor_test_system_data_links "${_phosphor_tpd_links}" CACHE INTERNAL "")
set(_phosphor_test_system_data_targets "${_phosphor_tpd_targets}" CACHE INTERNAL "")
foreach(_phosphor_tpd_var names ambient dirs links targets index dir used name)
    unset(_phosphor_tpd_${_phosphor_tpd_var})
endforeach()
unset(_phosphor_tpd_var)

# The CMake code that makes the links of a sandbox, for this module and for the
# CTest include file of phosphor_gtest_discover_tests(). A global property, not
# a cache variable, because a cache value cannot hold a newline. It reads the sandbox
# from _phosphor_xdg. It first removes each link of an earlier configure, whose
# system data folders were others. It reads only the folders of the sandbox,
# never the folders that a link names.
set_property(GLOBAL PROPERTY _PHOSPHOR_TEST_LINK_CODE "
set(_phosphor_links \"${_phosphor_test_system_data_links}\")
set(_phosphor_targets \"${_phosphor_test_system_data_targets}\")
file(GLOB _phosphor_paths LIST_DIRECTORIES true \"\${_phosphor_xdg}/system-*/*\")
foreach(_phosphor_path IN LISTS _phosphor_paths)
  set(_phosphor_children \"\${_phosphor_path}\")
  if(NOT IS_SYMLINK \"\${_phosphor_path}\" AND IS_DIRECTORY \"\${_phosphor_path}\")
    file(GLOB _phosphor_children LIST_DIRECTORIES true \"\${_phosphor_path}/*\")
  endif()
  foreach(_phosphor_child IN LISTS _phosphor_children)
    file(RELATIVE_PATH _phosphor_link \"\${_phosphor_xdg}\" \"\${_phosphor_child}\")
    if(IS_SYMLINK \"\${_phosphor_child}\" AND NOT _phosphor_link IN_LIST _phosphor_links)
      file(REMOVE \"\${_phosphor_child}\")
    endif()
  endforeach()
endforeach()
foreach(_phosphor_link _phosphor_target IN ZIP_LISTS _phosphor_links _phosphor_targets)
  cmake_path(GET _phosphor_link PARENT_PATH _phosphor_parent)
  file(MAKE_DIRECTORY \"\${_phosphor_xdg}/\${_phosphor_parent}\")
  # A link that is right stays, so a test that runs at the same time keeps it.
  set(_phosphor_current \"\")
  if(IS_SYMLINK \"\${_phosphor_xdg}/\${_phosphor_link}\")
    file(READ_SYMLINK \"\${_phosphor_xdg}/\${_phosphor_link}\" _phosphor_current)
  endif()
  if(NOT _phosphor_current STREQUAL _phosphor_target)
    file(CREATE_LINK \"\${_phosphor_target}\" \"\${_phosphor_xdg}/\${_phosphor_link}\" SYMBOLIC)
  endif()
endforeach()
")

# Fails when <dir> cannot be a data folder of a test: a relative path, or a
# path with a character that splits XDG_DATA_DIRS or a CMake list, or that
# breaks the CTest include file of phosphor_gtest_discover_tests().
function(_phosphor_check_test_data_dir _dir)
    if(NOT IS_ABSOLUTE "${_dir}")
        message(FATAL_ERROR "The data folder '${_dir}' of a test is not an absolute path")
    endif()
    if(_dir MATCHES "[:;\"$\\]")
        message(FATAL_ERROR "The data folder '${_dir}' of a test has a character that XDG_DATA_DIRS cannot hold")
    endif()
endfunction()

# Makes the system data folders of the sandbox <xdg>, with their links, and
# sets <out> to the XDG_DATA_DIRS of them, with each of <extra> first.
function(_phosphor_make_test_data_dirs _xdg _out)
    set(_value "")
    foreach(_extra IN LISTS ARGN)
        _phosphor_check_test_data_dir("${_extra}")
        list(APPEND _value "${_extra}")
    endforeach()
    foreach(_dir IN LISTS _phosphor_test_system_data_dirs)
        file(MAKE_DIRECTORY "${_xdg}/${_dir}")
        list(APPEND _value "${_xdg}/${_dir}")
    endforeach()
    set(_phosphor_xdg "${_xdg}")
    get_property(_code GLOBAL PROPERTY _PHOSPHOR_TEST_LINK_CODE)
    cmake_language(EVAL CODE "${_code}")
    list(JOIN _value ":" _value)
    set(${_out} "${_value}" PARENT_SCOPE)
endfunction()

# Sets XDG_DATA_DIRS in the ENVIRONMENT of the isolated <test>: the folders of
# phosphor_add_test_data_dirs() (PHOSPHOR_TEST_DATA_DIRS), then the system data
# folders of its sandbox (PHOSPHOR_TEST_XDG). It replaces the XDG_DATA_DIRS of
# an earlier call, so a second isolation of the test (such as the sweep of
# phosphor_apply_directory_test_isolation()) keeps the folders. It stops at an
# XDG_DATA_DIRS that a caller put in the ENVIRONMENT, which it would otherwise
# drop. phosphor_check_test_isolation() reads the value from
# PHOSPHOR_TEST_XDG_DATA_DIRS.
function(_phosphor_set_test_data_dirs _test_name)
    get_property(_xdg TEST ${_test_name} PROPERTY PHOSPHOR_TEST_XDG)
    get_property(_own TEST ${_test_name} PROPERTY PHOSPHOR_TEST_DATA_DIRS)
    get_property(_set TEST ${_test_name} PROPERTY PHOSPHOR_TEST_XDG_DATA_DIRS)
    get_property(_env TEST ${_test_name} PROPERTY ENVIRONMENT)
    foreach(_entry IN LISTS _env)
        if(_entry MATCHES "^XDG_DATA_DIRS=(.*)$" AND NOT CMAKE_MATCH_1 STREQUAL _set)
            message(FATAL_ERROR "The test '${_test_name}' sets XDG_DATA_DIRS in its ENVIRONMENT. Give its "
                                "folders with phosphor_add_test_data_dirs().")
        endif()
    endforeach()
    _phosphor_make_test_data_dirs("${_xdg}" _value ${_own})
    list(FILTER _env EXCLUDE REGEX "^XDG_DATA_DIRS=")
    list(APPEND _env "XDG_DATA_DIRS=${_value}")
    set_property(TEST ${_test_name} PROPERTY ENVIRONMENT "${_env}")
    set_property(TEST ${_test_name} PROPERTY PHOSPHOR_TEST_XDG_DATA_DIRS "${_value}")
endfunction()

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

# The socket variables that every test gets.
set(_phosphor_test_socket_variables PHOSPHOR_APPEARANCE_SOCKET PHOSPHOR_PLACEMENT_SOCKET CACHE INTERNAL "")

# Sets <out> to a list of <variable>=<path> for the socket variables of the
# suite and those of ARGN. The path is in <directory>, with the name of the
# socket: EXAMPLE_HOST_SOCKET gives <directory>/example-host.sock.
function(_phosphor_test_sockets _directory _out)
    set(_variables ${_phosphor_test_socket_variables} ${ARGN})
    list(REMOVE_DUPLICATES _variables)
    set(_sockets "")
    foreach(_variable IN LISTS _variables)
        if(NOT _variable MATCHES "^[A-Z][A-Z0-9_]*_SOCKET$")
            message(FATAL_ERROR "SOCKET_VARIABLES: '${_variable}' is not the variable of a socket, such as "
                                "EXAMPLE_SOCKET")
        endif()
        string(REGEX REPLACE "_SOCKET$" "" _name "${_variable}")
        string(TOLOWER "${_name}" _name)
        string(REPLACE "_" "-" _name "${_name}")
        list(APPEND _sockets "${_variable}=${_directory}/${_name}.sock")
    endforeach()
    set(${_out} "${_sockets}" PARENT_SCOPE)
endfunction()

# The XDG sandbox (test-xdg/<xdg-key>) with the sockets of the test, the HOME
# (test-home/<test>) and the default timeout of the registered test <test>.
# ARGN: more socket variables.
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
    _phosphor_test_sockets("${_xdg}" _sockets ${ARGN})
    set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT
        "XDG_CONFIG_HOME=${_xdg}/config"
        "XDG_DATA_HOME=${_xdg}/data"
        "XDG_STATE_HOME=${_xdg}/state"
        "XDG_CACHE_HOME=${_xdg}/cache"
        ${_sockets})
    # phosphor_add_test_data_dirs() reads the sandbox from PHOSPHOR_TEST_XDG.
    set_property(TEST ${_test_name} PROPERTY PHOSPHOR_TEST_XDG "${_xdg}")
    _phosphor_set_test_data_dirs(${_test_name})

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
#   phosphor_apply_test_isolation(<target> [<test-name>] [SOCKET_VARIABLES <variable>...])
#
# SOCKET_VARIABLES names the variables of more sockets that the test must not
# reach (EXAMPLE_SOCKET for the app `example`, as
# IpcRouter::socketEnvironmentVariable() of phosphor-ipc gives it). Each gets a
# path in the sandbox, where nothing listens.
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
    cmake_parse_arguments(_pati "" "" "SOCKET_VARIABLES" ${ARGN})
    set(_test_name "${_target}")
    if(_pati_UNPARSED_ARGUMENTS)
        list(GET _pati_UNPARSED_ARGUMENTS 0 _test_name)
    endif()

    _phosphor_set_test_launcher(${_target})
    # The XDG sandbox is keyed on the target, the HOME on the test.
    _phosphor_isolate_test_environment(${_test_name} ${_target} ${_pati_SOCKET_VARIABLES})
endfunction()

# Apply the XDG sandbox, the sockets, the HOME and the default timeout
# to registered tests whose command is not a target by name: a script, a shell command, or a
# program given as $<TARGET_FILE:...>. Such a test gets no TEST_LAUNCHER,
# because CTest uses that property only for a command that names a target.
#
#   phosphor_apply_command_test_isolation(<test>... [SOCKET_VARIABLES <variable>...])
#
# Call AFTER add_test(), in the directory of the test. The XDG sandbox is
# keyed on the test name.
function(phosphor_apply_command_test_isolation)
    cmake_parse_arguments(_pacti "" "" "SOCKET_VARIABLES" ${ARGN})
    foreach(_pacti_test IN LISTS _pacti_UNPARSED_ARGUMENTS)
        _phosphor_isolate_test_environment(${_pacti_test} ${_pacti_test} ${_pacti_SOCKET_VARIABLES})
    endforeach()
endfunction()

# gtest_discover_tests() with the test isolation for each test that it finds.
#
#   phosphor_gtest_discover_tests(<target> [DATA_DIRS <dir>...]
#                                 [SOCKET_VARIABLES <variable>...]
#                                 [<gtest_discover_tests() option>...])
#
# The other options go to gtest_discover_tests() unchanged. The discovered tests
# exist only when CTest runs, so phosphor_apply_test_isolation() cannot reach
# them. This function sets the private-bus TEST_LAUNCHER of <target> before the
# discovery, which then runs each test through it. It also adds a CTest include
# file after the one of the discovery. That file gives each discovered test its
# own XDG sandbox (test-xdg/<test>) with the sockets in it (SOCKET_VARIABLES
# as in phosphor_apply_test_isolation()), XDG_DATA_DIRS and HOME
# (test-home/<test>), and creates them. DATA_DIRS gives
# the absolute folders of data that each test reads, which come before the
# system data folders of the sandbox in XDG_DATA_DIRS. The cases of one target
# run as separate processes at the same time, so they do not share a sandbox.
# The variables go in ENVIRONMENT_MODIFICATION, because a CTest include file
# cannot append to ENVIRONMENT. ENVIRONMENT in PROPERTIES stays as it is, but
# must not set XDG_DATA_DIRS. ENVIRONMENT_MODIFICATION in PROPERTIES is
# refused, because the include file replaces it. A test without TIMEOUT in
# PROPERTIES gets 120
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
    set(_pgdt_options NO_PRETTY_TYPES NO_PRETTY_VALUES)
    set(_pgdt_one_value TEST_PREFIX TEST_SUFFIX TEST_FILTER WORKING_DIRECTORY TEST_LIST DISCOVERY_TIMEOUT
                        XML_OUTPUT_DIR DISCOVERY_MODE)
    set(_pgdt_multi_value EXTRA_ARGS DISCOVERY_EXTRA_ARGS PROPERTIES)
    # DATA_DIRS and SOCKET_VARIABLES are not options of gtest_discover_tests(),
    # so they do not go there.
    set(_pgdt_own_value DATA_DIRS SOCKET_VARIABLES)
    set(_pgdt_args "")
    set(_pgdt_in_own_value FALSE)
    foreach(_pgdt_arg IN LISTS ARGN)
        if(_pgdt_arg IN_LIST _pgdt_own_value)
            set(_pgdt_in_own_value TRUE)
            continue()
        endif()
        if(_pgdt_arg IN_LIST _pgdt_options OR _pgdt_arg IN_LIST _pgdt_one_value
           OR _pgdt_arg IN_LIST _pgdt_multi_value)
            set(_pgdt_in_own_value FALSE)
        endif()
        if(NOT _pgdt_in_own_value)
            list(APPEND _pgdt_args "${_pgdt_arg}")
        endif()
    endforeach()
    cmake_parse_arguments(_pgdt "${_pgdt_options}" "${_pgdt_one_value}" "${_pgdt_multi_value};${_pgdt_own_value}"
                          ${ARGN})
    set(_pgdt_list_var "${_target}_TESTS")
    if(_pgdt_TEST_LIST)
        set(_pgdt_list_var "${_pgdt_TEST_LIST}")
    endif()
    # A property name, not a value: no value of a property is either word.
    if("ENVIRONMENT_MODIFICATION" IN_LIST _pgdt_PROPERTIES)
        message(FATAL_ERROR "phosphor_gtest_discover_tests: '${_target}' sets ENVIRONMENT_MODIFICATION, "
                            "which the test isolation replaces. Use ENVIRONMENT.")
    endif()
    if(_pgdt_PROPERTIES MATCHES "(^|;)XDG_DATA_DIRS=")
        message(FATAL_ERROR "phosphor_gtest_discover_tests: '${_target}' sets XDG_DATA_DIRS in ENVIRONMENT, "
                            "which the test isolation replaces. Give the folders in DATA_DIRS.")
    endif()
    foreach(_pgdt_dir IN LISTS _pgdt_DATA_DIRS)
        _phosphor_check_test_data_dir("${_pgdt_dir}")
    endforeach()
    set(_pgdt_timeout_property " TIMEOUT 120")
    if("TIMEOUT" IN_LIST _pgdt_PROPERTIES)
        set(_pgdt_timeout_property "")
    endif()

    _phosphor_set_test_launcher(${_target})

    include(GoogleTest)
    get_property(_pgdt_before DIRECTORY PROPERTY TEST_INCLUDE_FILES)
    gtest_discover_tests(${_target} ${_pgdt_args})
    get_property(_pgdt_after DIRECTORY PROPERTY TEST_INCLUDE_FILES)
    list(REMOVE_ITEM _pgdt_after ${_pgdt_before})

    # XDG_DATA_DIRS: the DATA_DIRS of the caller, then the system data folders
    # of the sandbox, with their links (see _phosphor_make_test_data_dirs()).
    set(_pgdt_data_dirs "${_pgdt_DATA_DIRS}")
    foreach(_pgdt_dir IN LISTS _phosphor_test_system_data_dirs)
        list(APPEND _pgdt_data_dirs "\${_phosphor_xdg}/${_pgdt_dir}")
    endforeach()
    list(JOIN _pgdt_data_dirs ":" _pgdt_data_dirs)
    list(TRANSFORM _phosphor_test_system_data_dirs PREPEND "\"\${_phosphor_xdg}/" OUTPUT_VARIABLE _pgdt_make_dirs)
    list(TRANSFORM _pgdt_make_dirs APPEND "\"")
    list(JOIN _pgdt_make_dirs " " _pgdt_make_dirs)

    # The sockets, as changes of ENVIRONMENT_MODIFICATION.
    _phosphor_test_sockets("\${_phosphor_xdg}" _pgdt_sockets ${_pgdt_SOCKET_VARIABLES})
    list(TRANSFORM _pgdt_sockets REPLACE "^([A-Z0-9_]+)=" "\\1=set:")

    get_property(_pgdt_link_code GLOBAL PROPERTY _PHOSPHOR_TEST_LINK_CODE)
    set(_pgdt_include "${CMAKE_CURRENT_BINARY_DIR}/${_target}_phosphor_isolation.cmake")
    file(WRITE "${_pgdt_include}"
"# Written by phosphor_gtest_discover_tests() (PhosphorTestIsolation.cmake).
foreach(_phosphor_test IN LISTS ${_pgdt_list_var})
  set(_phosphor_xdg \"${CMAKE_BINARY_DIR}/test-xdg/\${_phosphor_test}\")
  set(_phosphor_home \"${CMAKE_BINARY_DIR}/test-home/\${_phosphor_test}\")
  file(MAKE_DIRECTORY \"\${_phosphor_xdg}/config\" \"\${_phosphor_xdg}/data\" \"\${_phosphor_xdg}/state\"
                      \"\${_phosphor_xdg}/cache\" ${_pgdt_make_dirs} \"\${_phosphor_home}\")
${_pgdt_link_code}  set_tests_properties(\"\${_phosphor_test}\" PROPERTIES${_pgdt_timeout_property} ENVIRONMENT_MODIFICATION
    \"XDG_CONFIG_HOME=set:\${_phosphor_xdg}/config;XDG_DATA_HOME=set:\${_phosphor_xdg}/data;XDG_STATE_HOME=set:\${_phosphor_xdg}/state;XDG_CACHE_HOME=set:\${_phosphor_xdg}/cache;${_pgdt_sockets};XDG_DATA_DIRS=set:${_pgdt_data_dirs};HOME=set:\${_phosphor_home}\")
endforeach()
")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_pgdt_include}")
    # phosphor_check_test_isolation() accepts these include files only.
    set_property(GLOBAL APPEND PROPERTY _PHOSPHOR_ISOLATED_TEST_INCLUDE_FILES ${_pgdt_after} "${_pgdt_include}")
    set_property(GLOBAL PROPERTY "_PHOSPHOR_TEST_SOCKETS_${_pgdt_include}" "${_pgdt_SOCKET_VARIABLES}")
endfunction()

# Give a test the folders of the data that it reads.
#
#   phosphor_add_test_data_dirs(<test> <dir>...)
#
# The isolation gives XDG_DATA_DIRS only the system data folders of the
# sandbox, so a test reads no installed data. A test that needs data, such as
# the packs or the scripts of its own source tree, names the absolute folders
# here, and they come first in its XDG_DATA_DIRS. Call it before or after the
# isolation, and again to add more folders. For a test that
# phosphor_gtest_discover_tests() finds, give DATA_DIRS to that function. Never
# set XDG_DATA_DIRS in the ENVIRONMENT of a test: the isolation and
# phosphor_check_test_isolation() refuse it.
function(phosphor_add_test_data_dirs _test_name)
    foreach(_patdd_dir IN LISTS ARGN)
        _phosphor_check_test_data_dir("${_patdd_dir}")
    endforeach()
    get_property(_patdd_dirs TEST ${_test_name} PROPERTY PHOSPHOR_TEST_DATA_DIRS)
    list(APPEND _patdd_dirs ${ARGN})
    set_property(TEST ${_test_name} PROPERTY PHOSPHOR_TEST_DATA_DIRS "${_patdd_dirs}")
    # Before the isolation, the isolation gives the folders.
    get_property(_patdd_xdg TEST ${_test_name} PROPERTY PHOSPHOR_TEST_XDG)
    if(_patdd_xdg)
        _phosphor_set_test_data_dirs(${_test_name})
    endif()
endfunction()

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
#   phosphor_apply_directory_test_isolation([SOCKET_VARIABLES <variable>...])
#
# SOCKET_VARIABLES is as in phosphor_apply_test_isolation(), for every test.
#
# Call it LAST in a tests CMakeLists: it reads the directory's TESTS property,
# so a test registered after the call is not covered.
function(phosphor_apply_directory_test_isolation)
    cmake_parse_arguments(_pdti "" "" "SOCKET_VARIABLES" ${ARGN})
    get_property(_pdti_tests DIRECTORY . PROPERTY TESTS)
    foreach(_pdti_test IN LISTS _pdti_tests)
        # These directories register with NAME == target; the guard keeps a
        # future non-target entry from breaking the configure.
        if(TARGET ${_pdti_test})
            phosphor_apply_test_isolation(${_pdti_test} SOCKET_VARIABLES ${_pdti_SOCKET_VARIABLES})
            # APPEND, never PROPERTIES ENVIRONMENT: a plain set would replace
            # the sandbox the helper just installed.
            phosphor_append_test_environment(${_pdti_test} "QT_QPA_PLATFORM=offscreen")
        endif()
    endforeach()
endfunction()

# Stop the configure when a test of this project runs without the isolation.
#
#   phosphor_check_test_isolation([NO_LAUNCHER] [EXCLUDE <test>...] [SOCKET_VARIABLES <variable>...])
#
# Every test needs the XDG sandbox, the sockets of the isolation, the XDG_DATA_DIRS
# of the isolation (with the folders of phosphor_add_test_data_dirs()) and a
# HOME of its own in its ENVIRONMENT. No ENVIRONMENT_MODIFICATION may change its
# XDG_DATA_DIRS. A test whose name is a target also needs the private-bus
# launcher, when dbus-run-session and CMake >= 3.29 are present. NO_LAUNCHER
# drops that rule for a project whose tests start the buses that they need and
# use phosphor_apply_command_test_isolation(). EXCLUDE names the tests that are
# not Qt programs, such as a Python script or a check that a tool of another
# project runs. SOCKET_VARIABLES names more sockets that every test needs, as
# the other functions take them. ECM's appstreamtest, which only validates a
# metadata file, is always excluded. The function walks every directory of the project, but not
# the trees of the dependencies under .cache/, so a tests folder that
# forgets the isolation, or a SET of ENVIRONMENT that replaces it, fails here.
# A CTest include file adds tests only when CTest runs, so the configure cannot
# see them. Each include file of a directory must come from
# phosphor_gtest_discover_tests(): a plain gtest_discover_tests() fails here.
# Call it last in the root CMakeLists.txt, after every test is registered.
function(phosphor_check_test_isolation)
    cmake_parse_arguments(_pcti "NO_LAUNCHER" "" "EXCLUDE;SOCKET_VARIABLES" ${ARGN})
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
                continue()
            endif()
            # phosphor_gtest_discover_tests() gives a second include file, the
            # discovery of CMake, which has no sockets of its own.
            get_property(_pcti_has_sockets GLOBAL PROPERTY "_PHOSPHOR_TEST_SOCKETS_${_pcti_include}" SET)
            if(_pcti_has_sockets)
                get_property(_pcti_missing GLOBAL PROPERTY "_PHOSPHOR_TEST_SOCKETS_${_pcti_include}")
                set(_pcti_given ${_phosphor_test_socket_variables} ${_pcti_missing})
                set(_pcti_missing ${_pcti_SOCKET_VARIABLES})
                list(REMOVE_ITEM _pcti_missing ${_pcti_given})
                if(_pcti_missing)
                    list(JOIN _pcti_missing ", " _pcti_missing)
                    list(APPEND _pcti_bad "the tests of ${_pcti_include} (no ${_pcti_missing}: they can reach a program of the session)")
                endif()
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
            set(_pcti_missing "")
            foreach(_pcti_variable IN LISTS _phosphor_test_socket_variables _pcti_SOCKET_VARIABLES)
                if(NOT _pcti_env MATCHES "(^|;)${_pcti_variable}=")
                    list(APPEND _pcti_missing "${_pcti_variable}")
                endif()
            endforeach()
            if(_pcti_missing)
                list(JOIN _pcti_missing ", " _pcti_missing)
                list(APPEND _pcti_bad "${_pcti_test} (no ${_pcti_missing}: it can reach a program of the session)")
                continue()
            endif()
            # The last XDG_DATA_DIRS of ENVIRONMENT is the one that the test
            # sees. It must be the one of the isolation.
            get_property(_pcti_data_dirs TEST ${_pcti_test} DIRECTORY "${_pcti_dir}"
                         PROPERTY PHOSPHOR_TEST_XDG_DATA_DIRS)
            set(_pcti_env_data_dirs "")
            foreach(_pcti_entry IN LISTS _pcti_env)
                if(_pcti_entry MATCHES "^XDG_DATA_DIRS=(.*)$")
                    set(_pcti_env_data_dirs "${CMAKE_MATCH_1}")
                endif()
            endforeach()
            get_property(_pcti_modification TEST ${_pcti_test} DIRECTORY "${_pcti_dir}"
                         PROPERTY ENVIRONMENT_MODIFICATION)
            if(NOT _pcti_data_dirs OR NOT _pcti_env_data_dirs STREQUAL _pcti_data_dirs
               OR _pcti_modification MATCHES "(^|;)XDG_DATA_DIRS=")
                list(APPEND _pcti_bad "${_pcti_test} (XDG_DATA_DIRS not from the isolation: use "
                                      "phosphor_add_test_data_dirs())")
                continue()
            endif()
            if(_phosphor_dbus_run_session AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.29
               AND NOT _pcti_NO_LAUNCHER AND TARGET ${_pcti_test})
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
