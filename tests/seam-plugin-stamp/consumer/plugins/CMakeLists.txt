# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

# 1. Q_PLUGIN_METADATA in a listed header, with UNITY_BUILD ON.
add_library(header_plugin MODULE header_plugin.cpp header_plugin.h)
set_target_properties(header_plugin PROPERTIES PREFIX "" UNITY_BUILD ON)
target_link_libraries(header_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(header_plugin)

# 2. Q_PLUGIN_METADATA in a header not listed in target_sources(), picked up
#    by AUTOMOC beside its .cpp, with UNITY_BUILD ON.
add_library(unlisted_header_plugin MODULE unlisted_header_plugin.cpp)
set_target_properties(unlisted_header_plugin PROPERTIES PREFIX "" UNITY_BUILD ON)
target_link_libraries(unlisted_header_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(unlisted_header_plugin)

# 3. Q_PLUGIN_METADATA in a .cpp file (#include "cpp_plugin.moc"), with
#    UNITY_BUILD ON.
add_library(cpp_plugin MODULE cpp_plugin.cpp)
set_target_properties(cpp_plugin PROPERTIES PREFIX "" UNITY_BUILD ON)
target_link_libraries(cpp_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(cpp_plugin)

# 4. Q_PLUGIN_METADATA in a header whose .cpp directly includes its moc output
#    (#include "moc_included_moc_plugin.cpp"), with UNITY_BUILD ON.
add_library(included_moc_plugin MODULE included_moc_plugin.cpp included_moc_plugin.h)
set_target_properties(included_moc_plugin PROPERTIES PREFIX "" UNITY_BUILD ON)
target_link_libraries(included_moc_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(included_moc_plugin)

# 5. Q_PLUGIN_METADATA in a header inside a separate INCLUDE_DIRECTORIES path
#    (not listed in SOURCES), included via #include "moc_separate_inc_plugin.cpp",
#    with UNITY_BUILD ON.
add_library(separate_inc_plugin MODULE separate_inc_plugin.cpp)
target_include_directories(separate_inc_plugin
    PRIVATE
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/separate_inc>"
        "${CMAKE_CURRENT_SOURCE_DIR}"
)
set_target_properties(separate_inc_plugin PROPERTIES PREFIX "" UNITY_BUILD ON)
target_link_libraries(separate_inc_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(separate_inc_plugin)

# 6. Q_PLUGIN_METADATA in a paired header beside its .cpp, included via
#    #include "dot_moc_plugin.moc", with UNITY_BUILD ON.
add_library(dot_moc_plugin MODULE dot_moc_plugin.cpp)
set_target_properties(dot_moc_plugin PROPERTIES PREFIX "" UNITY_BUILD ON)
target_link_libraries(dot_moc_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(dot_moc_plugin)

# 7. Q_PLUGIN_METADATA in a header, with UNITY_BUILD OFF and a custom
#    AUTOGEN_BUILD_DIR.
add_library(custom_autogen_plugin MODULE header_plugin.cpp header_plugin.h)
set_target_properties(custom_autogen_plugin PROPERTIES
    PREFIX ""
    UNITY_BUILD OFF
    AUTOGEN_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/custom_autogen"
)
target_link_libraries(custom_autogen_plugin PRIVATE stamp_core Qt6::Core)
phosphor_stamp_seam_plugin(custom_autogen_plugin)
