# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 ${PHOSPHORRENDERING_QT_MIN} REQUIRED COMPONENTS Test)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    function(phosphor_apply_test_isolation _target)
    endfunction()
    function(phosphor_append_test_environment _test_name)
        set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT ${ARGN})
    endfunction()
endif()

# Quick-free core test: links ONLY PhosphorRendering::Core (no Qt6::Quick, no Qt6::Svg).
add_executable(pr_test_shaderpass test_shaderpass.cpp)
target_link_libraries(pr_test_shaderpass
    PRIVATE
        PhosphorRendering::Core
        Qt6::Core
        Qt6::Gui
        Qt6::GuiPrivate
        Qt6::ShaderToolsPrivate
        Qt6::Test
)
add_test(NAME pr_test_shaderpass COMMAND pr_test_shaderpass)
phosphor_apply_test_isolation(pr_test_shaderpass)
set_property(TEST pr_test_shaderpass APPEND PROPERTY LABELS "phosphorrendering")
phosphor_append_test_environment(pr_test_shaderpass "QT_QPA_PLATFORM=offscreen")

if(PHOSPHOR_RENDERING_QUICK)
    add_executable(pr_test_rendering_dod test_rendering_dod.cpp)
    target_link_libraries(pr_test_rendering_dod
        PRIVATE
            PhosphorRendering::PhosphorRendering
            Qt6::Core
            Qt6::Gui
            Qt6::GuiPrivate
            Qt6::Quick
            Qt6::Test
            ${CMAKE_DL_LIBS}
    )
    add_test(NAME pr_test_rendering_dod COMMAND pr_test_rendering_dod)
    phosphor_apply_test_isolation(pr_test_rendering_dod)
    set_property(TEST pr_test_rendering_dod APPEND PROPERTY LABELS "phosphorrendering")
    phosphor_append_test_environment(pr_test_rendering_dod "QT_QPA_PLATFORM=offscreen")

    add_executable(pr_test_rendering_benchmark test_rendering_benchmark.cpp)
    target_link_libraries(pr_test_rendering_benchmark
        PRIVATE
            PhosphorRendering::PhosphorRendering
            Qt6::Core
            Qt6::Gui
            Qt6::GuiPrivate
            Qt6::Quick
            Qt6::Test
    )
    add_test(NAME pr_test_rendering_benchmark COMMAND pr_test_rendering_benchmark)
    phosphor_apply_test_isolation(pr_test_rendering_benchmark)
    set_property(TEST pr_test_rendering_benchmark APPEND PROPERTY LABELS "phosphorrendering" "bench")
    phosphor_append_test_environment(pr_test_rendering_benchmark "QT_QPA_PLATFORM=offscreen")
endif()
