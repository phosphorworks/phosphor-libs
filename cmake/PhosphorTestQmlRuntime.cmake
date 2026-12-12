# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# phosphor_apply_test_qml_runtime_fixes()
#
# Gives each test program of this tree the QML runtime fixes that an app
# applies in its main() (PhosphorPaths::applyQmlRuntimeFixes()). Qt 6.8 to
# 6.12.1 can destroy the JavaScript wrapper of a live object during an
# incremental collection of the QML engine (QTBUG-152364). A QML test then
# reads a member of a live object as undefined ("Cannot find member data")
# and fails in some runs only. Below Qt 6.12.2 the fixes turn the incremental
# collection off. From Qt 6.12.2 they do nothing.
#
# A test program is an executable that this configure declares in a tests/
# directory at any depth, as for phosphor_share_test_pch(). The function links
# PhosphorTestQmlRuntime.cpp into each one that links Qt Qml or Qt Quick,
# directly or through a target of this tree. That source applies the fixes
# before main().
#
# Call it from the root CMakeLists.txt after every test is declared. A target
# declared after the call does not get the fixes.

include_guard(GLOBAL)

# _phosphor_targets_below() comes from PhosphorTestPch.cmake.
# _phosphor_link_closure() comes from PhosphorSuite.cmake, which the root
# CMakeLists.txt includes before the libraries.
include("${CMAKE_CURRENT_LIST_DIR}/PhosphorTestPch.cmake")

set(_phosphor_test_qml_runtime_source "${CMAKE_CURRENT_LIST_DIR}/PhosphorTestQmlRuntime.cpp"
    CACHE INTERNAL "")

function(phosphor_apply_test_qml_runtime_fixes)
    # A tree built without Qt has no QML test.
    if(NOT TARGET PhosphorPaths::PhosphorPaths)
        return()
    endif()
    set(_fixes "${PROJECT_NAME}_test_qml_runtime")
    _phosphor_targets_below("${CMAKE_CURRENT_SOURCE_DIR}" _targets)
    set(_linked 0)
    foreach(_target IN LISTS _targets)
        get_target_property(_type ${_target} TYPE)
        get_target_property(_dir ${_target} SOURCE_DIR)
        # Relative, so that a checkout under a folder named tests does not
        # make every program a test.
        file(RELATIVE_PATH _dir "${CMAKE_CURRENT_SOURCE_DIR}" "${_dir}")
        if(NOT _type STREQUAL "EXECUTABLE" OR NOT _dir MATCHES "(^|/)tests(/|$)")
            continue()
        endif()
        _phosphor_link_closure(_closure ${_target})
        if(NOT _closure MATCHES "(^|;)Qt6?::(Qml|Quick)")
            continue()
        endif()
        if(NOT TARGET ${_fixes})
            add_library(${_fixes} OBJECT "${_phosphor_test_qml_runtime_source}")
            target_link_libraries(${_fixes} PUBLIC PhosphorPaths::PhosphorPaths)
            # Its objects go into executables with and without -fPIE.
            set_target_properties(${_fixes} PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
        endif()
        # Set the property, because target_link_libraries() with PRIVATE fails
        # on a target that uses the plain signature.
        set_property(TARGET ${_target} APPEND PROPERTY LINK_LIBRARIES ${_fixes})
        math(EXPR _linked "${_linked} + 1")
    endforeach()
    message(STATUS "QML runtime fixes (QTBUG-152364): linked into ${_linked} test programs")
endfunction()
