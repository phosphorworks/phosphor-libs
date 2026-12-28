# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later

find_package(Qt6 REQUIRED COMPONENTS Test Quick Gui Qml)

# Shared test isolation: a private D-Bus session (so a test that touches D-Bus
# cannot activate the INSTALLED daemon, which then holds the test's stdout pipe
# open and hangs ctest after the test itself passed) plus a per-target XDG
# sandbox (so nothing writes into the developer's real ~/.config).
# CMAKE_CURRENT_LIST_DIR, not CMAKE_SOURCE_DIR: the latter is the repo root
# in-tree but this LIBRARY's directory in a standalone configure, so the include
# looked for libs/<lib>/cmake/PhosphorTestIsolation.cmake and hard-failed at
# generate time. The relative walk reaches the repo root from either. The EXISTS
# guard covers the remaining case, a genuine extracted `git subtree split` where
# the repo-root module is not in the subtree at all.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake")
    include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/PhosphorTestIsolation.cmake)
else()
    # Stand-ins so the call sites below need no guard of their own.
    # phosphor_append_test_environment is reproduced EXACTLY, because it is
    # self-contained and because callers use it for things like
    # QT_QPA_PLATFORM=offscreen that the tests need to pass at all — a no-op
    # there would break them rather than merely un-isolate them. The isolation
    # helper degrades to nothing: its private D-Bus session and XDG sandbox need
    # module-level state that does not exist without the module.
    function(phosphor_apply_test_isolation _target)
    endfunction()
    function(phosphor_append_test_environment _test_name)
        set_property(TEST ${_test_name} APPEND PROPERTY ENVIRONMENT ${ARGN})
    endfunction()
endif()

# ─── Test plugin fixtures ──────────────────────────────────────────────────────
#
# Every bar-widget test plugin is fake_plugin/fakeplugin.cpp built once per
# variant. A variant differs only in its generated fake_plugin_config.h (IID,
# factory id and the switches below) and metadata.json (embedded by
# Q_PLUGIN_METADATA), both written to a per-variant directory on the target's
# include path, where moc finds the metadata file. Each library lands at
# ${PHOSPHOR_REGISTRY_FIXTURE_DIR}/<variant>.so, and the tests copy it into
# temporary search paths.
set(PHOSPHOR_REGISTRY_FIXTURE_DIR ${CMAKE_CURRENT_BINARY_DIR}/fixtures)
set(phosphorregistry_fixture_targets "")

# phosphorregistry_add_fake_plugin(<variant> FACTORY_ID <id> METADATA <json body>
#     [IID <iid>] [NULL_FACTORY] [NO_INTERFACE] [UNRESOLVED_SYMBOL]
#     [ABORT_ON_LOAD] [NO_ABI | ABI <entry>...])
#
# Without IID the variant declares PhosphorRegistryBarWidgetPlugin_iid itself,
# so the fixtures cannot drift from the header. METADATA must not contain a
# ';', which CMake would split the argument on.
#   NULL_FACTORY       createFactory() returns nullptr.
#   NO_INTERFACE       the root object does not implement IBarWidgetPlugin.
#   UNRESOLVED_SYMBOL  createFactory() calls a function no library defines.
#                      Built with -fplt and linked with -z undefs and -z lazy,
#                      the call goes through a lazily bound PLT slot, so only
#                      an eager bind at load time can catch it. Without -fplt
#                      a -fno-plt in CXXFLAGS would bind it at dlopen anyway.
#   ABORT_ON_LOAD      the library ends the process when it is mapped.
# The ABI stamp is the one phosphor_stamp_seam_plugin() writes, unless NO_ABI
# leaves it out or ABI gives the entries of the "Abi" list instead.
function(phosphorregistry_add_fake_plugin variant)
    cmake_parse_arguments(ARG "NULL_FACTORY;NO_INTERFACE;UNRESOLVED_SYMBOL;ABORT_ON_LOAD;NO_ABI"
        "IID;FACTORY_ID;METADATA" "ABI" ${ARGN})
    set(target phosphor_registry_fixture_${variant})
    set(configDir ${CMAKE_CURRENT_BINARY_DIR}/fixture-config/${variant})
    if(ARG_IID)
        set(FAKE_PLUGIN_IID_EXPR "\"${ARG_IID}\"")
    else()
        set(FAKE_PLUGIN_IID_EXPR "PhosphorRegistryBarWidgetPlugin_iid")
    endif()
    set(FAKE_FACTORY_ID "${ARG_FACTORY_ID}")
    foreach(flag NULL_FACTORY NO_INTERFACE UNRESOLVED_SYMBOL ABORT_ON_LOAD)
        if(ARG_${flag})
            set(FAKE_${flag} 1)
        else()
            set(FAKE_${flag} 0)
        endif()
    endforeach()
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/fake_plugin/fake_plugin_config.h.in
                   ${configDir}/fake_plugin_config.h @ONLY)
    # Written to a scratch file and copied only when it differs, so an
    # unchanged metadata.json keeps its timestamp and does not re-run moc.
    file(WRITE ${configDir}/metadata.json.tmp "${ARG_METADATA}\n")
    configure_file(${configDir}/metadata.json.tmp ${configDir}/metadata.json COPYONLY)

    add_library(${target} MODULE ${CMAKE_CURRENT_SOURCE_DIR}/fake_plugin/fakeplugin.cpp)
    target_include_directories(${target} PRIVATE ${configDir})
    target_link_libraries(${target}
        PRIVATE
            PhosphorRegistry::PhosphorRegistry
            Qt6::Core
            Qt6::Gui
            Qt6::Qml
            Qt6::Quick
    )
    if(ARG_UNRESOLVED_SYMBOL)
        target_compile_options(${target} PRIVATE -fplt)
        target_link_options(${target} PRIVATE "LINKER:-z,undefs" "LINKER:-z,lazy")
    endif()
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        OUTPUT_NAME ${variant}
        LIBRARY_OUTPUT_DIRECTORY ${PHOSPHOR_REGISTRY_FIXTURE_DIR}
        AUTOMOC ON
    )
    if(ARG_ABI)
        foreach(entry IN LISTS ARG_ABI)
            set_property(TARGET ${target} APPEND PROPERTY AUTOMOC_MOC_OPTIONS "-MAbi=${entry}")
        endforeach()
        set(stampFile "${configDir}/abi_stamp.txt")
        _phosphor_write_abi_stamp_file(${target} "${stampFile}" "${ARG_ABI}\n")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/fake_plugin/fakeplugin.cpp" TARGET_DIRECTORY ${target}
            APPEND PROPERTY OBJECT_DEPENDS "${stampFile}")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/fake_plugin/fakeplugin.cpp" TARGET_DIRECTORY ${target}
            PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
    elseif(NOT ARG_NO_ABI)
        phosphor_stamp_seam_plugin(${target})
    endif()
    set(phosphorregistry_fixture_targets ${phosphorregistry_fixture_targets} ${target} PARENT_SCOPE)
endfunction()

phosphorregistry_add_fake_plugin(fake-plugin FACTORY_ID "fake-plugin"
    METADATA [=[{ "Id": "fake-plugin", "ApiVersion": 1 }]=])
# fake-plugin again, with one more metadata field.
phosphorregistry_add_fake_plugin(fake-plugin-extra FACTORY_ID "fake-plugin"
    METADATA [=[{ "Id": "fake-plugin", "ApiVersion": 1, "Extra": true }]=])
phosphorregistry_add_fake_plugin(fake-plugin-secondary FACTORY_ID "fake-plugin-secondary"
    METADATA [=[{ "Id": "fake-plugin-secondary", "ApiVersion": 1 }]=])
# The metadata says one id and the factory another.
phosphorregistry_add_fake_plugin(fake-plugin-idmismatch FACTORY_ID "fake-other"
    METADATA [=[{ "Id": "fake-plugin-idmismatch", "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-nullfactory FACTORY_ID "fake-plugin-nullfactory" NULL_FACTORY
    METADATA [=[{ "Id": "fake-plugin-nullfactory", "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-nointerface FACTORY_ID "fake-plugin-nointerface" NO_INTERFACE
    METADATA [=[{ "Id": "fake-plugin-nointerface", "ApiVersion": 1 }]=])
# A broken build of fake-plugin-retry: same id, but it cannot be loaded. The
# retry test replaces it with the working fake-plugin-retry.
phosphorregistry_add_fake_plugin(fake-plugin-unresolved FACTORY_ID "fake-plugin-retry" UNRESOLVED_SYMBOL
    METADATA [=[{ "Id": "fake-plugin-retry", "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-retry FACTORY_ID "fake-plugin-retry"
    METADATA [=[{ "Id": "fake-plugin-retry", "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-wrongapi FACTORY_ID "fake-plugin-wrongapi"
    METADATA [=[{ "Id": "fake-plugin-wrongapi", "ApiVersion": 2 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-noapi FACTORY_ID "fake-plugin-noapi"
    METADATA [=[{ "Id": "fake-plugin-noapi" }]=])
phosphorregistry_add_fake_plugin(fake-plugin-stringapi FACTORY_ID "fake-plugin-stringapi"
    METADATA [=[{ "Id": "fake-plugin-stringapi", "ApiVersion": "1" }]=])
phosphorregistry_add_fake_plugin(fake-plugin-wrongiid FACTORY_ID "fake-plugin-wrongiid"
    IID "org.phosphor_works.Test.NotABarWidget/1"
    METADATA [=[{ "Id": "fake-plugin-wrongiid", "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-noid FACTORY_ID "fake-plugin-noid"
    METADATA [=[{ "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-badid FACTORY_ID "../escape"
    METADATA [=[{ "Id": "../escape", "ApiVersion": 1 }]=])
# The JSON escape decodes to a real newline at the end of the id.
phosphorregistry_add_fake_plugin(fake-plugin-newline FACTORY_ID "fake-plugin-newline"
    METADATA [=[{ "Id": "fake-plugin-newline\n", "ApiVersion": 1 }]=])

# The ABI stamp. The repository of PhosphorRegistry is loaded in every test
# process, as the repository of a host's libraries is.
get_target_property(phosphorregistry_repository PhosphorRegistry PHOSPHOR_REPOSITORY)
get_target_property(phosphorregistry_repository_version PhosphorRegistry PHOSPHOR_REPOSITORY_VERSION)
get_target_property(phosphorregistry_repository_digest PhosphorRegistry PHOSPHOR_REPOSITORY_DIGEST)
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)" _ "${phosphorregistry_repository_version}")
set(phosphorregistry_major "${CMAKE_MATCH_1}")
set(phosphorregistry_minor "${CMAKE_MATCH_2}")
math(EXPR phosphorregistry_other_minor "${phosphorregistry_minor} + 1")
if(phosphorregistry_repository_digest MATCHES "^0")
    string(REGEX REPLACE "^." "1" phosphorregistry_other_digest "${phosphorregistry_repository_digest}")
else()
    string(REGEX REPLACE "^." "0" phosphorregistry_other_digest "${phosphorregistry_repository_digest}")
endif()
# Built against another minor version of the loaded repository.
phosphorregistry_add_fake_plugin(fake-plugin-abi-wrong FACTORY_ID "fake-plugin-abi-wrong" ABORT_ON_LOAD
    ABI "${phosphorregistry_repository} ${phosphorregistry_major}.${phosphorregistry_other_minor}+${phosphorregistry_repository_digest}"
    METADATA [=[{ "Id": "fake-plugin-abi-wrong", "ApiVersion": 1 }]=])
# Built against the same major.minor, but a different public-header digest.
phosphorregistry_add_fake_plugin(fake-plugin-abi-wrong-digest FACTORY_ID "fake-plugin-abi-wrong-digest" ABORT_ON_LOAD
    ABI "${phosphorregistry_repository} ${phosphorregistry_major}.${phosphorregistry_minor}+${phosphorregistry_other_digest}"
    METADATA [=[{ "Id": "fake-plugin-abi-wrong-digest", "ApiVersion": 1 }]=])
# Built against the same major.minor, with no digest (older plugin format).
phosphorregistry_add_fake_plugin(fake-plugin-abi-nodigest FACTORY_ID "fake-plugin-abi-nodigest" ABORT_ON_LOAD
    ABI "${phosphorregistry_repository} ${phosphorregistry_major}.${phosphorregistry_minor}"
    METADATA [=[{ "Id": "fake-plugin-abi-nodigest", "ApiVersion": 1 }]=])
# The right version and digest, and a repository this process has not loaded.
phosphorregistry_add_fake_plugin(fake-plugin-abi-foreign FACTORY_ID "fake-plugin-abi-foreign"
    ABI "${phosphorregistry_repository} ${phosphorregistry_major}.${phosphorregistry_minor}+${phosphorregistry_repository_digest}" "ExampleRepository 7.1+0123456789abcdef"
    METADATA [=[{ "Id": "fake-plugin-abi-foreign", "ApiVersion": 1 }]=])
phosphorregistry_add_fake_plugin(fake-plugin-abi-none FACTORY_ID "fake-plugin-abi-none" ABORT_ON_LOAD NO_ABI
    METADATA [=[{ "Id": "fake-plugin-abi-none", "ApiVersion": 1 }]=])
# A version with a patch part, which the stamp never has.
phosphorregistry_add_fake_plugin(fake-plugin-abi-malformed FACTORY_ID "fake-plugin-abi-malformed" ABORT_ON_LOAD
    ABI "${phosphorregistry_repository} ${phosphorregistry_major}.${phosphorregistry_minor}.0+${phosphorregistry_repository_digest}"
    METADATA [=[{ "Id": "fake-plugin-abi-malformed", "ApiVersion": 1 }]=])
# A malformed digest (non-hex and wrong length).
phosphorregistry_add_fake_plugin(fake-plugin-abi-baddigest FACTORY_ID "fake-plugin-abi-baddigest" ABORT_ON_LOAD
    ABI "${phosphorregistry_repository} ${phosphorregistry_major}.${phosphorregistry_minor}+nothex"
    METADATA [=[{ "Id": "fake-plugin-abi-baddigest", "ApiVersion": 1 }]=])

# A shared library that is not a Qt plugin.
add_library(phosphor_registry_fixture_plain MODULE ${CMAKE_CURRENT_SOURCE_DIR}/fake_plugin/plain.cpp)
set_target_properties(phosphor_registry_fixture_plain PROPERTIES
    PREFIX ""
    OUTPUT_NAME plain
    LIBRARY_OUTPUT_DIRECTORY ${PHOSPHOR_REGISTRY_FIXTURE_DIR}
)
list(APPEND phosphorregistry_fixture_targets phosphor_registry_fixture_plain)

# ─── Tests ─────────────────────────────────────────────────────────────────────

function(phosphorregistry_add_test name)
    add_executable(${name} ${name}.cpp)
    # Core propagates PUBLIC from PhosphorRegistry, which links nothing
    # QML. Qt6::Test is test-specific. Qt6::Quick (and through it Gui and
    # Qml) is needed by the QQuickItem helpers used in test_registry_helpers.h.
    target_link_libraries(${name}
        PRIVATE
            PhosphorRegistry::PhosphorRegistry
            Qt6::Test
            Qt6::Quick
    )
    add_test(NAME ${name} COMMAND ${name})
    phosphor_apply_test_isolation(${name})
    set_property(TEST ${name} APPEND PROPERTY LABELS "phosphorregistry")
    phosphor_append_test_environment(${name} "QT_QPA_PLATFORM=offscreen")
endfunction()

phosphorregistry_add_test(test_phosphor_registry)
# The shared baseline-plus-keyed-overrides container the four shader-assignment
# trees hold. Tested here rather than through any one tree: all four used to
# hand-write it, and the copies drifted, so the contract belongs where the one
# copy lives. One of its four consumers (OverlayShaderTree) has no unit test at
# all, which left the empty-key refusal and clearOverride's return value unpinned
# for that payload entirely.
phosphorregistry_add_test(test_path_keyed_overrides)
phosphorregistry_add_test(test_phosphor_registry_metadatapack_loader)
phosphorregistry_add_test(test_phosphor_registry_plugincatalog)
phosphorregistry_add_test(test_phosphor_registry_pluginloader)
phosphorregistry_add_test(test_registry_dod)
target_link_libraries(test_registry_dod PRIVATE ${CMAKE_DL_LIBS})
phosphorregistry_add_test(test_registry_benchmark)
set_property(TEST test_registry_benchmark APPEND PROPERTY LABELS "bench")

# The plugin tests stage the fixtures, check with dlopen(RTLD_NOLOAD) whether a
# library is mapped, and assert on the catalog's info lines, which a
# developer's QT_LOGGING_RULES could otherwise switch off. One rule only: ctest
# splits an ENVIRONMENT value on ';'.
foreach(test test_phosphor_registry_plugincatalog test_phosphor_registry_pluginloader)
    target_compile_definitions(${test}
        PRIVATE PHOSPHOR_REGISTRY_FIXTURE_DIR="${PHOSPHOR_REGISTRY_FIXTURE_DIR}"
                PHOSPHOR_REGISTRY_TEST_REPOSITORY="${phosphorregistry_repository}"
                PHOSPHOR_REGISTRY_TEST_REPOSITORY_VERSION="${phosphorregistry_repository_version}"
                PHOSPHOR_REGISTRY_TEST_REPOSITORY_DIGEST="${phosphorregistry_repository_digest}"
                PHOSPHOR_REGISTRY_TEST_OTHER_DIGEST="${phosphorregistry_other_digest}")
    target_link_libraries(${test} PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(${test} ${phosphorregistry_fixture_targets})
    phosphor_append_test_environment(${test} "QT_LOGGING_RULES=phosphorregistry.*=true")
endforeach()

# A library linked with mold, which puts the GNU property note (aligned to 8
# bytes), the build id and the repository note (both padded to 4) in one note
# segment. The catalog test links it and must find its repository note.
# Without ld.mold, which the compiler runs for LINKER_TYPE MOLD, or before
# CMake 3.29 (LINKER_TYPE), the test skips the case.
find_program(PHOSPHOR_REGISTRY_TEST_MOLD NAMES ld.mold)
if(PHOSPHOR_REGISTRY_TEST_MOLD AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.29)
    add_library(phosphor_registry_test_mold_notes SHARED mold_notes/mold_notes.cpp)
    set_target_properties(phosphor_registry_test_mold_notes PROPERTIES LINKER_TYPE MOLD)
    target_link_options(phosphor_registry_test_mold_notes PRIVATE "LINKER:--build-id")
    _phosphor_mark_repository(phosphor_registry_test_mold_notes)
    target_link_libraries(test_phosphor_registry_plugincatalog PRIVATE phosphor_registry_test_mold_notes)
    target_compile_definitions(test_phosphor_registry_plugincatalog
        PRIVATE PHOSPHOR_REGISTRY_TEST_MOLD_LIBRARY="$<TARGET_FILE_NAME:phosphor_registry_test_mold_notes>")
endif()
