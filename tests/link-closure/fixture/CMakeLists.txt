# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Checks the targets that _phosphor_link_closure() finds from fixture_app.
# The libraries are imported, as from an installed tree of Phosphor
# libraries, and each one links the next only through a generator
# expression in its link interface:
#
#   fixture_app -> Fixture::Plugin -> $<LINK_ONLY:Fixture::Module>
#               -> $<$<CONFIG:Debug>:Fixture::Debug> and $<TARGET_NAME_IF_EXISTS:Fixture::Base>
#
# A static library exports a link that it makes PRIVATE as $<LINK_ONLY:...>.
#
# Fixture::Module also links Fixture::First and Fixture::Second in one
# expression. Its ";" splits the list into "$<...:Fixture::First" and
# "Fixture::Second>".

cmake_minimum_required(VERSION 3.25)
project(FixtureClosure LANGUAGES NONE)

include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")

foreach(_name IN ITEMS Plugin Module Base Debug First Second)
    add_library(Fixture::${_name} STATIC IMPORTED)
    set_target_properties(Fixture::${_name} PROPERTIES PHOSPHOR_REPOSITORY fixture)
endforeach()
set_target_properties(Fixture::Plugin PROPERTIES INTERFACE_LINK_LIBRARIES "$<LINK_ONLY:Fixture::Module>")
set_target_properties(Fixture::Module PROPERTIES
    INTERFACE_LINK_LIBRARIES
    "$<$<CONFIG:Debug>:Fixture::Debug>;$<TARGET_NAME_IF_EXISTS:Fixture::Base>;$<$<BOOL:1>:Fixture::First;Fixture::Second>")

add_library(fixture_app INTERFACE)
target_link_libraries(fixture_app INTERFACE Fixture::Plugin)

_phosphor_link_closure(_closure fixture_app)
message(STATUS "closure: ${_closure}")
foreach(_expected IN ITEMS fixture_app Fixture::Plugin Fixture::Module Fixture::Debug Fixture::Base Fixture::First
                           Fixture::Second)
    if(NOT _expected IN_LIST _closure)
        message(FATAL_ERROR "The link closure of fixture_app has no ${_expected}: ${_closure}")
    endif()
endforeach()
