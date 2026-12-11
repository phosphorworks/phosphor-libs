# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# phosphor_link_firewall(<name> TARGETS <target>...
#                        [FORBID <regex>...] [ALLOW <regex>...] [NO_APP]
#                        [REASON <text>])
#
# Fails the configure when a <target> reaches a forbidden target through its
# link closure, or compiles with a forbidden include directory. A library tree
# uses it to keep a layer free of a dependency, and an app uses it to keep a
# tier of its own to the libraries that it may use.
#
# The link closure of a target is its own links (PUBLIC and PRIVATE), then the
# interface links of each target that those name, recursively, through the
# targets of the build and imported targets alike. The error names the whole
# chain of links, so the edge to remove is visible.
#
# - FORBID: a target of the closure whose name matches one of these regular
#   expressions is forbidden.
# - ALLOW: when given, a target of the closure that matches none of these
#   regular expressions is forbidden. An alias counts with the name of the
#   target that it aliases.
# - NO_APP: a target of the closure that the app defines, and an include
#   directory of the target or of its closure that lies in the app's
#   directories, are forbidden. The app is every directory of the build that is
#   not in the calling library tree (PROJECT_SOURCE_DIR and PROJECT_BINARY_DIR
#   where the function is called) and not a dependency that CPM or
#   FetchContent added (its build directory is below FETCHCONTENT_BASE_DIR). A
#   library tree configured on its own has no app, and the check passes.
# - REASON: the text that the error gives as the reason for the rule.
#
# The check runs at the end of the top-level directory, so it also sees links
# and include directories that the app adds after the call. Each name of
# TARGETS must be a target then, or the configure fails: a stale name would
# guard nothing.

function(phosphor_link_firewall name)
    cmake_parse_arguments(arg "NO_APP" "REASON" "TARGETS;FORBID;ALLOW" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_TARGETS OR NOT (arg_FORBID OR arg_ALLOW OR arg_NO_APP))
        message(FATAL_ERROR "phosphor_link_firewall: <name> TARGETS <target>... and at least one of "
                            "FORBID <regex>..., ALLOW <regex>... or NO_APP, got: ${name} ${ARGN}")
    endif()
    # The rule is kept in global properties under its name, for the deferred
    # call, which sees no variable of this scope.
    set(_key "_PHOSPHOR_LINK_FIREWALL_${name}")
    get_property(_defined GLOBAL PROPERTY ${_key}_TARGETS SET)
    if(_defined)
        message(FATAL_ERROR "phosphor_link_firewall: a firewall named ${name} exists already")
    endif()
    set_property(GLOBAL PROPERTY ${_key}_TARGETS "${arg_TARGETS}")
    set_property(GLOBAL PROPERTY ${_key}_FORBID "${arg_FORBID}")
    set_property(GLOBAL PROPERTY ${_key}_ALLOW "${arg_ALLOW}")
    set_property(GLOBAL PROPERTY ${_key}_NO_APP "${arg_NO_APP}")
    set_property(GLOBAL PROPERTY ${_key}_REASON "${arg_REASON}")
    if(DEFINED FETCHCONTENT_BASE_DIR)
        set(_deps_dir "${FETCHCONTENT_BASE_DIR}")
    else()
        set(_deps_dir "${CMAKE_BINARY_DIR}/_deps")
    endif()
    set_property(GLOBAL PROPERTY ${_key}_LIBRARY_DIRS "${PROJECT_SOURCE_DIR};${PROJECT_BINARY_DIR};${_deps_dir}")
    cmake_language(EVAL CODE
        "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _phosphor_link_firewall_check [[${name}]])")
endfunction()

# _phosphor_link_firewall_item(<raw> <var>)
#
# The target name that a link item carries, without the wrappers that pass it
# to the link step, or empty for an item that names no target of the build:
# a directory marker (::@...) or an install-only entry. An alias answers the
# target that it aliases.
function(_phosphor_link_firewall_item raw out)
    set(_item "${raw}")
    if(_item MATCHES "^::@" OR _item MATCHES "^\\$<INSTALL_INTERFACE:")
        set(${out} "" PARENT_SCOPE)
        return()
    endif()
    while(_item MATCHES "^\\$<(LINK_ONLY|BUILD_INTERFACE|BUILD_LOCAL_INTERFACE):(.*)>$")
        set(_item "${CMAKE_MATCH_2}")
    endwhile()
    if(TARGET "${_item}")
        get_target_property(_aliased "${_item}" ALIASED_TARGET)
        if(_aliased)
            set(_item "${_aliased}")
        endif()
    endif()
    set(${out} "${_item}" PARENT_SCOPE)
endfunction()

# _phosphor_link_firewall_under(<var> <path> <dir>...)
#
# TRUE when <path> is one of the directories or below one.
function(_phosphor_link_firewall_under out path)
    cmake_path(NORMAL_PATH path)
    foreach(_dir IN LISTS ARGN)
        if(NOT _dir)
            continue()
        endif()
        cmake_path(NORMAL_PATH _dir)
        # A prefix compare, not a regular expression: a path can hold +, ( or .
        string(REGEX REPLACE "/$" "" _dir "${_dir}")
        string(LENGTH "${_dir}/" _length)
        string(SUBSTRING "${path}/" 0 ${_length} _prefix)
        if(_prefix STREQUAL "${_dir}/")
            set(${out} TRUE PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${out} FALSE PARENT_SCOPE)
endfunction()

# _phosphor_link_firewall_app_dirs(<app var> <library var> <library dirs>...)
#
# Walks the directories of the build from the top. A directory whose source
# or build directory is below one of <library dirs> belongs to a library. Any
# other belongs to the app. Answers the source and build directories of each,
# as two lists of roots.
function(_phosphor_link_firewall_app_dirs app_out library_out)
    set(_library_roots ${ARGN})
    set(_app_roots)
    set(_queue "${CMAKE_SOURCE_DIR}")
    while(_queue)
        list(POP_FRONT _queue _dir)
        get_property(_binary DIRECTORY "${_dir}" PROPERTY BINARY_DIR)
        _phosphor_link_firewall_under(_source_in "${_dir}" ${ARGN})
        _phosphor_link_firewall_under(_binary_in "${_binary}" ${ARGN})
        if(_source_in OR _binary_in)
            list(APPEND _library_roots "${_dir}" "${_binary}")
        else()
            list(APPEND _app_roots "${_dir}" "${_binary}")
        endif()
        get_property(_subdirs DIRECTORY "${_dir}" PROPERTY SUBDIRECTORIES)
        list(APPEND _queue ${_subdirs})
    endwhile()
    list(REMOVE_DUPLICATES _app_roots)
    list(REMOVE_DUPLICATES _library_roots)
    set(${app_out} "${_app_roots}" PARENT_SCOPE)
    set(${library_out} "${_library_roots}" PARENT_SCOPE)
endfunction()

# _phosphor_link_firewall_in_app(<var> <path> <app roots> <library roots>)
#
# TRUE when <path> lies in a directory of the app and in no directory of a
# library: a dependency's source can lie inside the app's directory, as CPM's
# cache does.
function(_phosphor_link_firewall_in_app out path app_roots library_roots)
    _phosphor_link_firewall_under(_in_app "${path}" ${app_roots})
    _phosphor_link_firewall_under(_in_library "${path}" ${library_roots})
    if(_in_app AND NOT _in_library)
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

# _phosphor_link_firewall_paths(<var> <include directories>)
#
# The absolute directories of an include directory list, for the build tree:
# a $<BUILD_INTERFACE:...> entry is unwrapped, an $<INSTALL_INTERFACE:...> one
# is left out, and any other generator expression is searched for absolute
# paths.
function(_phosphor_link_firewall_paths out)
    set(_paths)
    foreach(_entry IN LISTS ARGN)
        if(_entry MATCHES "^\\$<INSTALL_INTERFACE:")
            continue()
        endif()
        while(_entry MATCHES "^\\$<(BUILD_INTERFACE|BUILD_LOCAL_INTERFACE):(.*)>$")
            set(_entry "${CMAKE_MATCH_2}")
        endwhile()
        if(_entry MATCHES "\\$<")
            string(REGEX MATCHALL "/[^;<>$,]+" _found "${_entry}")
            list(APPEND _paths ${_found})
        elseif(IS_ABSOLUTE "${_entry}")
            list(APPEND _paths "${_entry}")
        endif()
    endforeach()
    set(${out} "${_paths}" PARENT_SCOPE)
endfunction()

function(_phosphor_link_firewall_check name)
    set(_key "_PHOSPHOR_LINK_FIREWALL_${name}")
    get_property(_targets GLOBAL PROPERTY ${_key}_TARGETS)
    get_property(_forbid GLOBAL PROPERTY ${_key}_FORBID)
    get_property(_allow GLOBAL PROPERTY ${_key}_ALLOW)
    get_property(_no_app GLOBAL PROPERTY ${_key}_NO_APP)
    get_property(_reason GLOBAL PROPERTY ${_key}_REASON)
    get_property(_library_dirs GLOBAL PROPERTY ${_key}_LIBRARY_DIRS)
    if(_reason)
        set(_reason " ${_reason}")
    endif()

    set(_unmatched)
    foreach(_target IN LISTS _targets)
        if(NOT TARGET "${_target}")
            list(APPEND _unmatched "${_target}")
        endif()
    endforeach()
    if(_unmatched)
        message(FATAL_ERROR "Firewall ${name}: no target is named ${_unmatched}. The firewall guards nothing "
                            "there, so a forbidden link would go unnoticed. Change the list to the real names.")
    endif()

    if(_no_app)
        _phosphor_link_firewall_app_dirs(_app_roots _library_roots ${_library_dirs})
    endif()

    foreach(_root IN LISTS _targets)
        _phosphor_link_firewall_item("${_root}" _root)
        # Breadth-first through the closure. Each target is visited once, so a
        # diamond costs nothing more and a cycle cannot loop. _via_<node>
        # holds the target that reached <node>, for the chain in the error.
        set(_seen "${_root}")
        set(_queue "${_root}")
        set(_closure)
        while(_queue)
            list(POP_FRONT _queue _node)
            if(NOT _node STREQUAL _root)
                list(APPEND _closure "${_node}")
            endif()
            if(NOT TARGET "${_node}")
                continue()
            endif()
            set(_links)
            if(_node STREQUAL _root)
                get_target_property(_own "${_node}" LINK_LIBRARIES)
                if(_own)
                    list(APPEND _links ${_own})
                endif()
            endif()
            get_target_property(_interface "${_node}" INTERFACE_LINK_LIBRARIES)
            if(_interface)
                list(APPEND _links ${_interface})
            endif()
            foreach(_raw IN LISTS _links)
                _phosphor_link_firewall_item("${_raw}" _item)
                if(_item STREQUAL "" OR _item IN_LIST _seen)
                    continue()
                endif()
                list(APPEND _seen "${_item}")
                list(APPEND _queue "${_item}")
                string(MAKE_C_IDENTIFIER "${_item}" _id)
                set(_via_${_id} "${_node}")
            endforeach()
        endwhile()

        foreach(_node IN LISTS _closure)
            set(_why "")
            foreach(_regex IN LISTS _forbid)
                if(_node MATCHES "${_regex}")
                    set(_why "matches the forbidden pattern ${_regex}")
                    break()
                endif()
            endforeach()
            if(NOT _why AND _allow)
                set(_allowed FALSE)
                foreach(_regex IN LISTS _allow)
                    if(_node MATCHES "${_regex}")
                        set(_allowed TRUE)
                        break()
                    endif()
                endforeach()
                if(NOT _allowed)
                    set(_why "matches none of the allowed patterns (${_allow})")
                endif()
            endif()
            if(NOT _why AND _no_app AND TARGET "${_node}")
                get_target_property(_imported "${_node}" IMPORTED)
                if(NOT _imported)
                    get_target_property(_source "${_node}" SOURCE_DIR)
                    _phosphor_link_firewall_in_app(_app "${_source}" "${_app_roots}" "${_library_roots}")
                    if(_app)
                        set(_why "is a target of the app (${_source})")
                    endif()
                endif()
            endif()
            if(_why)
                _phosphor_link_firewall_chain(_chain "${_root}" "${_node}")
                message(FATAL_ERROR "Firewall ${name}: ${_root} reaches ${_node}, which ${_why}, "
                                    "through its link closure: ${_chain}.${_reason} Remove that link from "
                                    "the target that carries it.")
            endif()
        endforeach()

        if(_no_app)
            # The include directories that the root compiles with: its own,
            # which hold the directory-level ones, and the interface of each
            # target of the closure.
            set(_carriers "${_root}")
            get_target_property(_own_dirs "${_root}" INCLUDE_DIRECTORIES)
            foreach(_node IN LISTS _closure)
                if(TARGET "${_node}")
                    get_target_property(_imported "${_node}" IMPORTED)
                    if(NOT _imported)
                        get_target_property(_node_dirs "${_node}" INTERFACE_INCLUDE_DIRECTORIES)
                        string(MAKE_C_IDENTIFIER "${_node}" _id)
                        set(_dirs_${_id} "${_node_dirs}")
                        list(APPEND _carriers "${_node}")
                    endif()
                endif()
            endforeach()
            foreach(_carrier IN LISTS _carriers)
                string(MAKE_C_IDENTIFIER "${_carrier}" _id)
                if(_carrier STREQUAL _root)
                    set(_raw_dirs "${_own_dirs}")
                else()
                    set(_raw_dirs "${_dirs_${_id}}")
                endif()
                if(NOT _raw_dirs)
                    continue()
                endif()
                _phosphor_link_firewall_paths(_paths ${_raw_dirs})
                foreach(_path IN LISTS _paths)
                    _phosphor_link_firewall_in_app(_app "${_path}" "${_app_roots}" "${_library_roots}")
                    if(_app)
                        if(_carrier STREQUAL _root)
                            set(_from "${_root} compiles with")
                        else()
                            _phosphor_link_firewall_chain(_chain "${_root}" "${_carrier}")
                            set(_from "${_root} reaches ${_carrier} (${_chain}), which gives it")
                        endif()
                        message(FATAL_ERROR "Firewall ${name}: ${_from} the include directory ${_path}, "
                                            "which is a directory of the app.${_reason} Remove that "
                                            "include directory.")
                    endif()
                endforeach()
            endforeach()
        endif()
    endforeach()
endfunction()

# _phosphor_link_firewall_chain(<var> <root> <node>)
#
# The chain "root -> ... -> node", from the _via_<target> variables of the
# caller's walk.
macro(_phosphor_link_firewall_chain out root node)
    set(${out} "${node}")
    set(_cursor "${node}")
    while(NOT _cursor STREQUAL "${root}")
        string(MAKE_C_IDENTIFIER "${_cursor}" _cursor_id)
        set(_cursor "${_via_${_cursor_id}}")
        set(${out} "${_cursor} -> ${${out}}")
    endwhile()
endmacro()
