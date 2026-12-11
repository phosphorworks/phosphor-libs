# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The library tree of the firewall fixture: an engine target, an interface
# target that it links, and the firewalls on the engine.

project(FixtureLib LANGUAGES CXX)

# Stand-ins for imported targets, such as Qt's.
add_library(Fake::Qml INTERFACE IMPORTED)
add_library(Fake::Other INTERFACE IMPORTED)

add_library(fixture_bridge INTERFACE)
add_library(fixture_engine STATIC "${CMAKE_BINARY_DIR}/empty.cpp")
# The tree's own include directory lies below the app's source directory, as a
# dependency in CPM's cache inside the app does. It is not the app's.
target_include_directories(fixture_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(fixture_engine PUBLIC fixture_bridge)

if(FIXTURE_CASE STREQUAL "forbid_chain")
    target_link_libraries(fixture_bridge INTERFACE Fake::Qml)
elseif(FIXTURE_CASE STREQUAL "allow")
    target_link_libraries(fixture_bridge INTERFACE Fake::Other)
endif()

phosphor_link_firewall(qml TARGETS fixture_engine FORBID "^Fake::Qml$")
if(FIXTURE_CASE MATCHES "^(clean|allow)$")
    phosphor_link_firewall(allowed TARGETS fixture_engine ALLOW "^fixture_" "^Fake::Qml$")
endif()
set(_targets fixture_engine)
if(FIXTURE_CASE STREQUAL "unmatched")
    list(APPEND _targets no_such_target)
endif()
phosphor_link_firewall(no-app TARGETS ${_targets} NO_APP REASON "The fixture library names no app.")
