# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The folder every Phosphor app's files live under in each XDG root, defined
# here once. It has no dependency, so a build without Qt can
# name its install destinations too. phosphor-paths includes it, compiles its
# C++ API from it and exports it from PhosphorPathsConfig.cmake.
#
# Include it at the top scope of the project that uses the name:
#   include("${PHOSPHOR_LIBS_CMAKE_DIR}/PhosphorSuite.cmake")
#   install(... DESTINATION ${KDE_INSTALL_DATADIR}/${PHOSPHOR_SUITE_DIRECTORY_NAME}/<tree>)

set(PHOSPHOR_SUITE_DIRECTORY_NAME "phosphor-works")
# The install functions below read the name from here, not from the variable,
# which is only set in the scope that included this file.
set_property(GLOBAL PROPERTY PHOSPHOR_SUITE_DIRECTORY_NAME "${PHOSPHOR_SUITE_DIRECTORY_NAME}")

# ── Installing the libraries ──────────────────────────────────────────────────
#
# A library tree installs in one of two ways:
#
# - As a developer install (the default): the shared libraries in the libdir,
#   their headers, export headers and CMake packages, the Qt and QML plugins in
#   Qt's directories, and the license notices in share/licenses/phosphor-libs.
#   This is what a library repository's own build and its CI install.
#
# - Embedded in an app: the app sets PHOSPHOR_EMBED_APP to its own name before
#   it adds the tree, and names its programs and plugins with
#   phosphor_install_embedded(FOR <target>...). Only the libraries that those
#   targets link, directly or through other libraries, are installed, with the
#   plugins, notices and data of the directories they come from, and only in
#   the app's own directories:
#
#     <libdir>/phosphor-works/<app>/                  the shared libraries
#     <libdir>/phosphor-works/<app>/plugins/<type>/   the Qt plugins
#     <libdir>/phosphor-works/<app>/qml/              the shared QML modules
#                                                     that the app names
#     share/licenses/<app>/                           the license notices
#     share/phosphor-works/<app>/                     data for the app's users
#
#   Headers, CMake packages, the development symlinks and the programs for
#   developers are not installed. A shared QML module is installed only when
#   the app names it in phosphor_install_embedded(QML_MODULES ...), because a
#   program loads it at run time and does not link it. Each app ships its
#   own copy of the libraries at the commit it pins, so two apps never install
#   the same file. A library finds its siblings, and a plugin the libraries,
#   through an $ORIGIN run path. phosphor_embedded_dirs() gives the app the
#   directories, for its own run paths and notices. The install rules are made
#   at the end of the app's top-level directory, when every target exists.

# Embedded, the install rules wait for the end of the app's top-level
# directory: _phosphor_embed_record notes a target or a file with the directory
# that registers it, and _phosphor_embed_finish installs what the app's
# targets use. A plugin goes with the shared libraries of its directory. A
# notice or data file goes with each library of its directory, also a static
# one.
function(_phosphor_embed_defer)
    get_property(_deferred GLOBAL PROPERTY _PHOSPHOR_EMBED_DEFERRED)
    if(NOT _deferred)
        set_property(GLOBAL PROPERTY _PHOSPHOR_EMBED_DEFERRED TRUE)
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _phosphor_embed_finish)
    endif()
endfunction()

# _phosphor_embed_record_target(<LIBRARY|PLUGIN> <target> <destination>)
function(_phosphor_embed_record_target kind target destination)
    _phosphor_embed_defer()
    set_target_properties(${target} PROPERTIES
        _PHOSPHOR_EMBED_DESTINATION "${destination}"
        _PHOSPHOR_EMBED_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(GLOBAL APPEND PROPERTY _PHOSPHOR_EMBED_${kind}S ${target})
endfunction()

# _phosphor_embed_record_file(<file> <destination> [<new name>])
function(_phosphor_embed_record_file file destination)
    _phosphor_embed_defer()
    # Absolute: the rule is made in the top-level directory.
    get_filename_component(file "${file}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    get_property(_count GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_COUNT)
    if(NOT _count)
        set(_count 0)
    endif()
    set_property(GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_count} "${file}")
    set_property(GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_count}_DESTINATION "${destination}")
    # ARGV2 only when it was passed: unset, it reads a caller's variable.
    set(_rename "")
    if(ARGC GREATER 2)
        set(_rename "${ARGV2}")
    endif()
    set_property(GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_count}_RENAME "${_rename}")
    set_property(GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_count}_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    math(EXPR _count "${_count} + 1")
    set_property(GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_COUNT ${_count})
endfunction()

# phosphor_install_embedded(FOR <target>... [QML_MODULES <uri>...])
#
# For an app that set PHOSPHOR_EMBED_APP: the programs and plugins that it
# installs. The embedded libraries that they link are installed, and no
# others. QML_MODULES names the shared QML modules (phosphor_install_qml_module)
# that these programs load at run time from the import directory that
# phosphor_embedded_dirs(QMLDIR) gives. Each module is installed there with the
# libraries that it links. Call it where the targets are made. It can be called
# more than once.
function(phosphor_install_embedded)
    cmake_parse_arguments(arg "" "" "FOR;QML_MODULES" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_FOR)
        message(FATAL_ERROR "phosphor_install_embedded: FOR <target>... [QML_MODULES <uri>...], got: ${ARGN}")
    endif()
    if(NOT PHOSPHOR_EMBED_APP)
        message(FATAL_ERROR "phosphor_install_embedded: set PHOSPHOR_EMBED_APP to the app's name before adding the libraries")
    endif()
    foreach(_target IN LISTS arg_FOR)
        if(NOT TARGET ${_target})
            message(FATAL_ERROR "phosphor_install_embedded: ${_target} is not a target")
        endif()
    endforeach()
    set_property(GLOBAL APPEND PROPERTY _PHOSPHOR_EMBED_ROOTS ${arg_FOR})
    if(arg_QML_MODULES)
        # The module trees may come after the app's programs, so the names are
        # resolved when the install rules are made.
        _phosphor_embed_defer()
        set_property(GLOBAL APPEND PROPERTY _PHOSPHOR_EMBED_QML_MODULES ${arg_QML_MODULES})
    endif()
endfunction()

# The targets that <roots> link, directly or through other targets, the roots
# included. Imported targets end the walk (Qt, the system's), except the
# Phosphor libraries of an installed tree. For those it follows the link
# interface and the shared libraries that they link PRIVATE, which the export
# lists in IMPORTED_LINK_DEPENDENT_LIBRARIES(_<CONFIG>) only.
function(_phosphor_link_closure out)
    set(_queue ${ARGN})
    set(_seen)
    while(_queue)
        list(POP_FRONT _queue _target)
        if(NOT TARGET "${_target}")
            continue()
        endif()
        get_target_property(_aliased "${_target}" ALIASED_TARGET)
        if(_aliased)
            set(_target "${_aliased}")
        endif()
        if(_target IN_LIST _seen)
            continue()
        endif()
        list(APPEND _seen "${_target}")
        get_target_property(_imported "${_target}" IMPORTED)
        if(_imported)
            # A Phosphor library of an installed tree: its link interface
            # names the Phosphor libraries it links, which are imported too.
            get_target_property(_repository "${_target}" PHOSPHOR_REPOSITORY)
            if(NOT _repository)
                continue()
            endif()
        endif()
        get_target_property(_type "${_target}" TYPE)
        set(_items)
        if(NOT _imported AND NOT _type STREQUAL "INTERFACE_LIBRARY")
            get_target_property(_links "${_target}" LINK_LIBRARIES)
            if(_links)
                list(APPEND _items ${_links})
            endif()
        endif()
        get_target_property(_links "${_target}" INTERFACE_LINK_LIBRARIES)
        if(_links)
            list(APPEND _items ${_links})
        endif()
        if(_imported AND NOT _type STREQUAL "INTERFACE_LIBRARY")
            get_target_property(_configs "${_target}" IMPORTED_CONFIGURATIONS)
            set(_dependent_properties IMPORTED_LINK_DEPENDENT_LIBRARIES)
            if(NOT _configs)
                set(_configs)
            endif()
            foreach(_config IN LISTS _configs)
                string(TOUPPER "${_config}" _config)
                list(APPEND _dependent_properties IMPORTED_LINK_DEPENDENT_LIBRARIES_${_config})
            endforeach()
            foreach(_property IN LISTS _dependent_properties)
                get_target_property(_links "${_target}" ${_property})
                if(_links)
                    list(APPEND _items ${_links})
                endif()
            endforeach()
        endif()
        foreach(_item IN LISTS _items)
            # ::@(dir) marks a link made from another directory. A generator
            # expression is searched for target names: a link it might add
            # counts. A token holds a colon only in "::". So in
            # $<LINK_ONLY:Qt6::Quick>, LINK_ONLY and Qt6::Quick are two tokens.
            # Only an imported target can have a single colon in its name, and
            # no Phosphor or Qt target has one.
            # A list splits at each ";", also in a generator expression, so an
            # item with "$<" or ">" can be a part of one.
            if(_item MATCHES "^::@")
                continue()
            endif()
            if(_item MATCHES "\\$<|>")
                string(REGEX MATCHALL "[A-Za-z0-9_.+-]+(::[A-Za-z0-9_.+-]+)*" _tokens "${_item}")
                foreach(_token IN LISTS _tokens)
                    if(TARGET "${_token}")
                        list(APPEND _queue "${_token}")
                    endif()
                endforeach()
            elseif(TARGET "${_item}")
                list(APPEND _queue "${_item}")
            endif()
        endforeach()
    endwhile()
    set(${out} ${_seen} PARENT_SCOPE)
endfunction()

function(_phosphor_embed_finish)
    get_property(_roots GLOBAL PROPERTY _PHOSPHOR_EMBED_ROOTS)
    if(NOT _roots)
        message(FATAL_ERROR "PHOSPHOR_EMBED_APP is \"${PHOSPHOR_EMBED_APP}\", but no phosphor_install_embedded(FOR ...) "
                            "names the programs and plugins of the app, so no Phosphor library would be installed.")
    endif()
    get_property(_qml_modules GLOBAL PROPERTY _PHOSPHOR_EMBED_QML_MODULES)
    list(REMOVE_DUPLICATES _qml_modules)
    set(_qml_plugins)
    foreach(_uri IN LISTS _qml_modules)
        get_property(_plugin GLOBAL PROPERTY _PHOSPHOR_QML_MODULE_PLUGIN_${_uri})
        if(NOT _plugin)
            message(FATAL_ERROR "phosphor_install_embedded names the QML module ${_uri}, but no library of this "
                                "build installs it as a shared module (phosphor_install_qml_module). Turn on the "
                                "option of the library that builds its SHARED variant (<LIBRARY>_QML_INSTALL). "
                                "A build directory can keep an OFF in its cache: set the option ON before the "
                                "tree is added, or configure with -D<option>=ON.")
        endif()
        list(APPEND _qml_plugins ${_plugin})
    endforeach()
    _phosphor_link_closure(_used ${_roots} ${_qml_plugins})
    get_property(_libraries GLOBAL PROPERTY _PHOSPHOR_EMBED_LIBRARYS)
    set(_directories)
    foreach(_target IN LISTS _libraries)
        if(_target IN_LIST _used)
            get_target_property(_destination ${_target} _PHOSPHOR_EMBED_DESTINATION)
            get_target_property(_directory ${_target} _PHOSPHOR_EMBED_DIRECTORY)
            install(TARGETS ${_target} LIBRARY DESTINATION ${_destination} NAMELINK_SKIP)
            list(APPEND _directories "${_directory}")
        endif()
    endforeach()
    foreach(_plugin IN LISTS _qml_plugins)
        get_target_property(_destination ${_plugin} _PHOSPHOR_EMBED_DESTINATION)
        get_target_property(_files ${_plugin} _PHOSPHOR_EMBED_QML_FILES)
        install(TARGETS ${_plugin} LIBRARY DESTINATION ${_destination})
        install(FILES ${_files} DESTINATION ${_destination})
    endforeach()
    # A notice or a data file also goes with the static library of its
    # directory: the code and the resources of the library are in the program.
    set(_file_directories ${_directories})
    foreach(_target IN LISTS _used)
        get_target_property(_imported ${_target} IMPORTED)
        if(NOT _imported)
            get_target_property(_directory ${_target} SOURCE_DIR)
            list(APPEND _file_directories "${_directory}")
        endif()
    endforeach()
    get_property(_plugins GLOBAL PROPERTY _PHOSPHOR_EMBED_PLUGINS)
    foreach(_target IN LISTS _plugins)
        get_target_property(_directory ${_target} _PHOSPHOR_EMBED_DIRECTORY)
        if(_directory IN_LIST _directories)
            get_target_property(_destination ${_target} _PHOSPHOR_EMBED_DESTINATION)
            install(TARGETS ${_target} LIBRARY DESTINATION ${_destination})
        endif()
    endforeach()
    get_property(_count GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_COUNT)
    if(_count)
        math(EXPR _last "${_count} - 1")
        foreach(_i RANGE ${_last})
            get_property(_directory GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_i}_DIRECTORY)
            if(_directory IN_LIST _file_directories)
                get_property(_file GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_i})
                get_property(_destination GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_i}_DESTINATION)
                get_property(_rename GLOBAL PROPERTY _PHOSPHOR_EMBED_FILE_${_i}_RENAME)
                set(_rename_args)
                if(_rename)
                    set(_rename_args RENAME "${_rename}")
                endif()
                install(FILES "${_file}" DESTINATION "${_destination}" ${_rename_args})
            endif()
        endforeach()
    endif()
endfunction()

# The install directories: ECM's when it set them, else GNUInstallDirs', so the
# functions also work in a library configured on its own. With PHOSPHOR_EMBED_APP
# also _phosphor_embed_libdir and _phosphor_embed_licensedir.
macro(_phosphor_install_dirs)
    if(NOT DEFINED KDE_INSTALL_BINDIR OR NOT DEFINED KDE_INSTALL_LIBDIR OR NOT DEFINED KDE_INSTALL_DATADIR)
        include(GNUInstallDirs)
    endif()
    set(_phosphor_bindir "${KDE_INSTALL_BINDIR}")
    set(_phosphor_libdir "${KDE_INSTALL_LIBDIR}")
    set(_phosphor_datadir "${KDE_INSTALL_DATADIR}")
    if(NOT _phosphor_bindir)
        set(_phosphor_bindir "${CMAKE_INSTALL_BINDIR}")
    endif()
    if(NOT _phosphor_libdir)
        set(_phosphor_libdir "${CMAKE_INSTALL_LIBDIR}")
    endif()
    if(NOT _phosphor_datadir)
        set(_phosphor_datadir "${CMAKE_INSTALL_DATADIR}")
    endif()
    set(_phosphor_qmldir "${KDE_INSTALL_QMLDIR}")
    if(NOT _phosphor_qmldir)
        set(_phosphor_qmldir "${_phosphor_libdir}/qt6/qml")
    endif()
    set(_phosphor_embed_libdir "")
    set(_phosphor_embed_licensedir "")
    set(_phosphor_embed_datadir "")
    if(PHOSPHOR_EMBED_APP)
        get_property(_phosphor_suite GLOBAL PROPERTY PHOSPHOR_SUITE_DIRECTORY_NAME)
        set(_phosphor_embed_libdir "${_phosphor_libdir}/${_phosphor_suite}/${PHOSPHOR_EMBED_APP}")
        set(_phosphor_embed_licensedir "${_phosphor_datadir}/licenses/${PHOSPHOR_EMBED_APP}")
        set(_phosphor_embed_datadir "${_phosphor_datadir}/${_phosphor_suite}/${PHOSPHOR_EMBED_APP}")
    endif()
endmacro()

# phosphor_embedded_dirs([LIBDIR <var>] [LICENSEDIR <var>] [QMLDIR <var>])
#
# For an app that set PHOSPHOR_EMBED_APP: the directory of the embedded
# libraries (its plugins are in plugins/ below it), of their license notices,
# and the QML import directory of the shared QML modules that the app names,
# relative to the install prefix.
function(phosphor_embedded_dirs)
    cmake_parse_arguments(arg "" "LIBDIR;LICENSEDIR;QMLDIR" "" ${ARGN})
    if(NOT PHOSPHOR_EMBED_APP)
        message(FATAL_ERROR "phosphor_embedded_dirs: set PHOSPHOR_EMBED_APP to the app's name before adding the libraries")
    endif()
    _phosphor_install_dirs()
    if(arg_LIBDIR)
        set(${arg_LIBDIR} "${_phosphor_embed_libdir}" PARENT_SCOPE)
    endif()
    if(arg_LICENSEDIR)
        set(${arg_LICENSEDIR} "${_phosphor_embed_licensedir}" PARENT_SCOPE)
    endif()
    if(arg_QMLDIR)
        set(${arg_QMLDIR} "${_phosphor_embed_libdir}/qml" PARENT_SCOPE)
    endif()
endfunction()

# ── The ABI stamp ─────────────────────────────────────────────────────────────
#
# Every Qt library of the Phosphor library repositories has SOVERSION 0, and
# the dynamic loader reuses a library that is already loaded when its SONAME
# matches. A plugin built against another minor version or public-header ABI
# of a repository than the one its host loaded would therefore bind to the
# host's copy with no error. Two marks let the host refuse such a plugin before
# it loads it:
#
# - phosphor_install_targets() records each library's repository name and
#   version from project() (PROJECT_NAME and PROJECT_VERSION, the repository
#   root in a full build). It also computes a 16-character lowercase hex
#   SHA-256 digest of the repository's public headers. It stores all three in
#   PHOSPHOR_REPOSITORY, PHOSPHOR_REPOSITORY_VERSION and
#   PHOSPHOR_REPOSITORY_DIGEST, and exports them with the target for installed
#   trees. A shared library also gets an ELF note, owner "phosphor-works",
#   type 1, with text "<repository> <version>+<digest>".
#   PhosphorRegistry::loadedRepositories() reads these notes from every object
#   loaded in the process.
# - phosphor_stamp_seam_plugin() writes the stamp into the metadata of a
#   plugin: "Abi", a list with one "<repository> <major>.<minor>+<digest>" for
#   each repository of the Phosphor libraries in the plugin's link closure.
#   PhosphorRegistry::PluginCatalog refuses a plugin with no stamp, and a
#   plugin whose stamp names a repository that the process has loaded at
#   another major.minor or another public-header digest.
#
# For packaging recipes, phosphor_write_abi_manifest() and
# phosphor_install_abi_manifest() write the same
# "<repository> <major>.<minor> <digest>" entries to a plain text file.

# phosphor_repository_abi_digest(<out_var> [SOURCE_DIR <dir>])
#
# Computes a deterministic 16-character lowercase hex SHA-256 digest of the
# public headers of the repository rooted at <dir> (default:
# PROJECT_SOURCE_DIR). It hashes every non-hidden file under <dir>/include/ and
# <dir>/libs/*/include/, sorted by POSIX relative path, combining each file's
# relative path and exact contents. Adding, removing, renaming or editing a
# public header changes the digest, while editing a .cpp file keeps it the
# same. In project mode, it watches the header directories with
# CONFIGURE_DEPENDS and adds each header to CMAKE_CONFIGURE_DEPENDS so header
# edits trigger a reconfigure. It caches the result per source directory for
# one configure run.
function(phosphor_repository_abi_digest out)
    cmake_parse_arguments(arg "" "SOURCE_DIR" "" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "phosphor_repository_abi_digest: <out_var> [SOURCE_DIR <dir>], got: ${ARGN}")
    endif()
    if(arg_SOURCE_DIR)
        set(_root "${arg_SOURCE_DIR}")
    else()
        set(_root "${PROJECT_SOURCE_DIR}")
    endif()
    get_filename_component(_root "${_root}" ABSOLUTE)
    string(SHA256 _cache_key "${_root}")
    get_property(_cached GLOBAL PROPERTY _PHOSPHOR_ABI_DIGEST_${_cache_key})
    if(_cached)
        set(${out} "${_cached}" PARENT_SCOPE)
        return()
    endif()

    get_property(_cmake_role GLOBAL PROPERTY CMAKE_ROLE)
    set(_configure_depends)
    if(_cmake_role STREQUAL "PROJECT")
        set(_configure_depends CONFIGURE_DEPENDS)
    endif()

    set(_include_dirs)
    file(GLOB _root_include LIST_DIRECTORIES true ${_configure_depends} "${_root}/include")
    foreach(_dir IN LISTS _root_include)
        if(IS_DIRECTORY "${_dir}")
            list(APPEND _include_dirs "${_dir}")
        endif()
    endforeach()
    file(GLOB _lib_includes LIST_DIRECTORIES true ${_configure_depends} "${_root}/libs/*/include")
    foreach(_dir IN LISTS _lib_includes)
        if(IS_DIRECTORY "${_dir}")
            list(APPEND _include_dirs "${_dir}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _include_dirs)
    list(SORT _include_dirs)

    set(_headers)
    foreach(_dir IN LISTS _include_dirs)
        file(GLOB_RECURSE _dir_headers ${_configure_depends} RELATIVE "${_root}" "${_dir}/*")
        list(APPEND _headers ${_dir_headers})
    endforeach()
    list(REMOVE_DUPLICATES _headers)
    list(SORT _headers)

    set(_abs_headers)
    set(_manifest "")
    foreach(_rel IN LISTS _headers)
        if(_rel MATCHES "(^|/)\\.")
            continue()
        endif()
        set(_abs "${_root}/${_rel}")
        if(IS_DIRECTORY "${_abs}")
            continue()
        endif()
        if(NOT EXISTS "${_abs}")
            message(FATAL_ERROR "phosphor_repository_abi_digest: public header \"${_abs}\" does not exist "
                                "(dangling symlink)")
        endif()
        list(APPEND _abs_headers "${_abs}")
        file(SHA256 "${_abs}" _file_hash)
        string(APPEND _manifest "${_file_hash} ${_rel}\n")
    endforeach()
    if(_abs_headers AND _cmake_role STREQUAL "PROJECT" AND CMAKE_SOURCE_DIR)
        set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_abs_headers})
    endif()

    string(SHA256 _full_digest "${_manifest}")
    string(SUBSTRING "${_full_digest}" 0 16 _digest)
    string(TOLOWER "${_digest}" _digest)
    set_property(GLOBAL PROPERTY _PHOSPHOR_ABI_DIGEST_${_cache_key} "${_digest}")
    set(${out} "${_digest}" PARENT_SCOPE)
endfunction()

function(_phosphor_record_repository_abi repo version digest)
    if(NOT version MATCHES "^([0-9]+)\\.([0-9]+)")
        return()
    endif()
    set_property(GLOBAL APPEND PROPERTY _PHOSPHOR_RECORDED_REPOSITORIES "${repo} ${CMAKE_MATCH_1}.${CMAKE_MATCH_2} ${digest}")
endfunction()

# _phosphor_mark_repository(<target>)
#
# Records the repository of the library <target> (see "The ABI stamp"). A
# program is left alone.
function(_phosphor_mark_repository target)
    get_target_property(_type ${target} TYPE)
    if(NOT _type MATCHES "^(SHARED|STATIC|MODULE|INTERFACE)_LIBRARY$")
        return()
    endif()
    if(NOT PROJECT_NAME MATCHES "^[A-Za-z0-9_.+-]+$" OR NOT PROJECT_VERSION MATCHES "^[0-9]+\\.[0-9]+")
        message(FATAL_ERROR "phosphor_install_targets(${target}): the project() of ${CMAKE_CURRENT_SOURCE_DIR} must "
                            "have a plain name and a VERSION, which name the library's repository in the ABI "
                            "stamp. It has \"${PROJECT_NAME}\" and \"${PROJECT_VERSION}\".")
    endif()
    phosphor_repository_abi_digest(_digest SOURCE_DIR "${PROJECT_SOURCE_DIR}")
    set_target_properties(${target} PROPERTIES
        PHOSPHOR_REPOSITORY "${PROJECT_NAME}"
        PHOSPHOR_REPOSITORY_VERSION "${PROJECT_VERSION}"
        PHOSPHOR_REPOSITORY_DIGEST "${_digest}")
    set_property(TARGET ${target} APPEND PROPERTY EXPORT_PROPERTIES
        PHOSPHOR_REPOSITORY PHOSPHOR_REPOSITORY_VERSION PHOSPHOR_REPOSITORY_DIGEST)
    _phosphor_record_repository_abi("${PROJECT_NAME}" "${PROJECT_VERSION}" "${_digest}")
    if(NOT _type STREQUAL "SHARED_LIBRARY")
        return()
    endif()
    set(_phosphor_note_text "${PROJECT_NAME} ${PROJECT_VERSION}+${_digest}")
    # The owner and type of the note, which PhosphorRegistry/AbiStamp.h
    # repeats. Set here, not at file scope: the function also runs in
    # directories that did not include this file.
    set(_phosphor_note_owner "phosphor-works")
    set(_phosphor_note_type 1)
    set(_source "${CMAKE_CURRENT_BINARY_DIR}/${target}_phosphor_repository_note.cpp")
    # Written only when the text changes, so a configure does not rebuild it.
    file(CONFIGURE OUTPUT "${_source}" @ONLY CONTENT [=[
// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
// Generated by phosphor_install_targets() in PhosphorSuite.cmake.
//
// The ELF note that names the repository, version and ABI digest of this
// library. The section is allocated, so the note is in a PT_NOTE segment of
// the loaded library, where PhosphorRegistry::loadedRepositories() finds it.
__asm__(".pushsection .note.phosphor-works.repository,\"a\",%note\n"
        ".balign 4\n"
        ".long 2f - 1f\n"
        ".long 4f - 3f\n"
        ".long @_phosphor_note_type@\n"
        "1: .asciz \"@_phosphor_note_owner@\"\n"
        "2: .balign 4\n"
        "3: .asciz \"@_phosphor_note_text@\"\n"
        "4: .balign 4\n"
        ".popsection\n");
]=])
    target_sources(${target} PRIVATE "${_source}")
    # Kept out of a unity source and of the precompiled header, which it does
    # not need. It is not marked GENERATED. CMake gives a GENERATED source a
    # placeholder build rule, and the clean of Ninja deletes the output of
    # that rule. The configure writes the file only once, so the next build
    # would not find it.
    set_source_files_properties("${_source}" TARGET_DIRECTORY ${target} PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION ON
        SKIP_PRECOMPILE_HEADERS ON
        SKIP_AUTOGEN ON)
endfunction()

# Collects the Phosphor repositories in the link closure of the given targets
# visible in this directory. Each entry is
# "<repository> <major>.<minor> <digest>", or "<repository> <major>.<minor>"
# when a target has no digest.
function(_phosphor_collect_repository_entries out)
    _phosphor_link_closure(_closure ${ARGN})
    set(_entries)
    foreach(_linked IN LISTS _closure)
        get_target_property(_repository ${_linked} PHOSPHOR_REPOSITORY)
        if(NOT _repository)
            continue()
        endif()
        get_target_property(_version ${_linked} PHOSPHOR_REPOSITORY_VERSION)
        if(NOT _version MATCHES "^([0-9]+)\\.([0-9]+)")
            message(FATAL_ERROR "PhosphorSuite: ${_linked} has the repository version "
                                "\"${_version}\", which has no major.minor")
        endif()
        set(_major "${CMAKE_MATCH_1}")
        set(_minor "${CMAKE_MATCH_2}")
        get_target_property(_digest ${_linked} PHOSPHOR_REPOSITORY_DIGEST)
        if(_digest)
            string(LENGTH "${_digest}" _digest_len)
            if(NOT _digest_len EQUAL 16 OR NOT _digest MATCHES "^[0-9a-f]+$")
                message(FATAL_ERROR "PhosphorSuite: ${_linked} has the repository digest "
                                    "\"${_digest}\", which is not 16 lowercase hex characters")
            endif()
            list(APPEND _entries "${_repository} ${_major}.${_minor} ${_digest}")
        else()
            list(APPEND _entries "${_repository} ${_major}.${_minor}")
        endif()
    endforeach()
    set(${out} ${_entries} PARENT_SCOPE)
endfunction()

# phosphor_stamp_seam_plugin(<target>)
#
# Writes the ABI stamp (see "The ABI stamp") into the metadata of the seam
# plugin <target>, a MODULE or SHARED library built with AUTOMOC whose
# source declares Q_PLUGIN_METADATA. The stamp is the top-level key "Abi" of
# the plugin metadata, which moc adds with its -M option, so the plugin's own
# metadata JSON stays as it is. phosphor_install_seam_plugin() calls it. Call
# it directly only for a plugin that is not installed, such as one that a
# test or PHOSPHOR_WORKS_PLUGIN_PATH loads from the build tree.
#
# The link closure is read twice, and the stamp has the repositories of both
# reads. The first read is at the end of the calling directory, which sees
# the imported targets that its find_package() calls made. The second read
# is at the end of the top-level directory, which sees the libraries that
# later directories define. So links added after the call count too. A
# library that only a subdirectory of the calling directory imports is in
# neither read. A plugin whose closure holds no Phosphor library stops the
# configure, because it cannot implement a seam.
function(phosphor_stamp_seam_plugin target)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "phosphor_stamp_seam_plugin: ${target} is not a target")
    endif()
    get_target_property(_aliased ${target} ALIASED_TARGET)
    get_target_property(_imported ${target} IMPORTED)
    get_target_property(_type ${target} TYPE)
    if(_aliased OR _imported OR NOT _type MATCHES "^(MODULE|SHARED)_LIBRARY$")
        message(FATAL_ERROR "phosphor_stamp_seam_plugin: ${target} must be a MODULE or SHARED library that this "
                            "project builds")
    endif()
    get_target_property(_stamped ${target} _PHOSPHOR_SEAM_STAMPED)
    if(_stamped)
        return()
    endif()
    set_target_properties(${target} PROPERTIES _PHOSPHOR_SEAM_STAMPED TRUE)
    cmake_language(EVAL CODE "cmake_language(DEFER CALL _phosphor_stamp_seam_plugin_read [[${target}]])")
    cmake_language(EVAL CODE
                   "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _phosphor_stamp_seam_plugin_now [[${target}]])")
endfunction()

# The stamp entries ("<repository> <major>.<minor>+<digest>", or
# "<repository> <major>.<minor>" when a target has no digest) of the Phosphor
# libraries in the link closure of <target> that this directory sees.
function(_phosphor_seam_stamp_entries out target)
    _phosphor_collect_repository_entries(_raw ${target})
    set(_entries)
    foreach(_item IN LISTS _raw)
        if(_item MATCHES "^([^ ]+) ([^ ]+) ([^ ]+)$")
            list(APPEND _entries "${CMAKE_MATCH_1} ${CMAKE_MATCH_2}+${CMAKE_MATCH_3}")
        else()
            list(APPEND _entries "${_item}")
        endif()
    endforeach()
    set(${out} ${_entries} PARENT_SCOPE)
endfunction()

# The first read, at the end of the calling directory.
function(_phosphor_stamp_seam_plugin_read target)
    _phosphor_seam_stamp_entries(_entries ${target})
    set_target_properties(${target} PROPERTIES _PHOSPHOR_SEAM_LOCAL_STAMP "${_entries}")
endfunction()

# Removes the AUTOMOC timestamp files of <target> so the next build runs
# cmake_autogen again. In depfile mode, the timestamp rule depends on moc and
# the parsed headers, not on AutogenInfo.json. When AUTOMOC_MOC_OPTIONS changes
# without touching a target source, the build skips cmake_autogen unless the
# timestamp is absent.
function(_phosphor_invalidate_autogen_timestamps target)
    get_target_property(_target_binary_dir ${target} BINARY_DIR)
    get_target_property(_autogen_dir ${target} AUTOGEN_BUILD_DIR)
    if(NOT _autogen_dir)
        set(_autogen_dir "${_target_binary_dir}/${target}_autogen")
    elseif(_autogen_dir MATCHES "\\$<")
        message(AUTHOR_WARNING
            "phosphor_stamp_seam_plugin(${target}): AUTOGEN_BUILD_DIR \"${_autogen_dir}\" uses a generator "
            "expression, so configure cannot remove its AUTOMOC timestamp files when the ABI stamp changes.")
        return()
    else()
        get_filename_component(_autogen_dir "${_autogen_dir}" ABSOLUTE BASE_DIR "${_target_binary_dir}")
    endif()
    if(NOT IS_DIRECTORY "${_autogen_dir}")
        return()
    endif()
    file(GLOB _timestamps LIST_DIRECTORIES false
        "${_autogen_dir}/timestamp"
        "${_autogen_dir}/timestamp_*")
    if(_timestamps)
        file(REMOVE ${_timestamps})
    endif()
endfunction()

# Writes <content> verbatim to <stamp_file> only when the file is missing or
# differs. Invalidates the AUTOMOC timestamps of <target> when the stamp
# changes.
function(_phosphor_write_abi_stamp_file target stamp_file content)
    if(EXISTS "${stamp_file}" AND NOT IS_DIRECTORY "${stamp_file}")
        file(READ "${stamp_file}" _previous)
        if(_previous STREQUAL content)
            return()
        endif()
    endif()
    file(WRITE "${stamp_file}" "${content}")
    _phosphor_invalidate_autogen_timestamps(${target})
endfunction()

function(_phosphor_stamp_seam_plugin_now target)
    get_target_property(_automoc ${target} AUTOMOC)
    if(NOT _automoc)
        message(FATAL_ERROR "phosphor_stamp_seam_plugin: ${target} must be built with AUTOMOC, which writes the "
                            "stamp into its metadata")
    endif()
    _phosphor_seam_stamp_entries(_stamp ${target})
    get_target_property(_local ${target} _PHOSPHOR_SEAM_LOCAL_STAMP)
    if(_local)
        list(APPEND _stamp ${_local})
    endif()
    list(REMOVE_DUPLICATES _stamp)
    list(SORT _stamp)
    if(NOT _stamp)
        message(FATAL_ERROR "phosphor_stamp_seam_plugin: ${target} links no Phosphor library, so it cannot "
                            "implement a seam. Link the library that declares the seam's interface.")
    endif()
    # Two copies of one repository at different versions or digests in one
    # closure: the loader keeps only one of each SONAME, so the plugin cannot
    # get both.
    set(_names)
    foreach(_entry IN LISTS _stamp)
        string(REGEX REPLACE " .*" "" _name "${_entry}")
        if(_name IN_LIST _names)
            message(FATAL_ERROR "phosphor_stamp_seam_plugin(${target}): its link closure has ${_name} at more "
                                "than one version or ABI digest: ${_stamp}")
        endif()
        list(APPEND _names "${_name}")
        set_property(TARGET ${target} APPEND PROPERTY AUTOMOC_MOC_OPTIONS "-MAbi=${_entry}")
    endforeach()
    set_target_properties(${target} PROPERTIES PHOSPHOR_SEAM_ABI "${_stamp}")

    # AUTOMOC runs moc again when its options change, once the timestamp is
    # absent. Remove the timestamp whenever the stamp changes, including an
    # upgrade from a pre-digest stamp or a missing stamp file. Leave it alone
    # when the stamp is unchanged so a reconfigure causes no rebuild.
    get_target_property(_target_source_dir ${target} SOURCE_DIR)
    get_target_property(_target_binary_dir ${target} BINARY_DIR)
    set(_stamp_file "${_target_binary_dir}/${target}_phosphor_abi_stamp.txt")
    _phosphor_write_abi_stamp_file(${target} "${_stamp_file}" "${_stamp}\n")

    # A plugin class in a header normally enters the build through
    # mocs_compilation.cpp. AUTOGEN declares that file and touches it when a
    # moc output changes. A .cpp file can also declare Q_PLUGIN_METADATA or
    # directly include a plugin header's moc file. That moc file is not a
    # declared output, so the build misses the new stamp until the next run.
    # Such a .cpp file depends on the stamp file and stays out of a unity
    # source.
    get_target_property(_sources ${target} SOURCES)

    set(_target_include_dirs)
    get_target_property(_raw_include_dirs ${target} INCLUDE_DIRECTORIES)
    if(_raw_include_dirs)
        foreach(_inc_dir IN LISTS _raw_include_dirs)
            if(_inc_dir MATCHES "^\\$<BUILD_INTERFACE:([^<>]+)>$")
                set(_inc_dir "${CMAKE_MATCH_1}")
            endif()
            if(NOT _inc_dir OR _inc_dir MATCHES "\\$<|>")
                continue()
            endif()
            get_filename_component(_inc_dir "${_inc_dir}" ABSOLUTE BASE_DIR "${_target_source_dir}")
            list(APPEND _target_include_dirs "${_inc_dir}")
        endforeach()
        list(REMOVE_DUPLICATES _target_include_dirs)
    endif()

    set(_target_headers)
    foreach(_src IN LISTS _sources)
        if(_src MATCHES "\\$<" OR NOT _src MATCHES "\\.(h|hh|hpp|hxx)$")
            continue()
        endif()
        if(NOT IS_ABSOLUTE "${_src}")
            if(EXISTS "${_target_source_dir}/${_src}")
                set(_src "${_target_source_dir}/${_src}")
            else()
                set(_src "${_target_binary_dir}/${_src}")
            endif()
        endif()
        list(APPEND _target_headers "${_src}")
    endforeach()
    get_target_property(_header_sets ${target} HEADER_SETS)
    if(_header_sets)
        foreach(_set_name IN LISTS _header_sets)
            if(_set_name STREQUAL "HEADERS")
                set(_set_prop HEADER_SET)
            else()
                set(_set_prop "HEADER_SET_${_set_name}")
            endif()
            get_target_property(_set_files ${target} ${_set_prop})
            if(NOT _set_files)
                continue()
            endif()
            foreach(_hdr_file IN LISTS _set_files)
                if(_hdr_file MATCHES "\\$<" OR NOT _hdr_file MATCHES "\\.(h|hh|hpp|hxx)$")
                    continue()
                endif()
                if(NOT IS_ABSOLUTE "${_hdr_file}")
                    if(EXISTS "${_target_source_dir}/${_hdr_file}")
                        set(_hdr_file "${_target_source_dir}/${_hdr_file}")
                    else()
                        set(_hdr_file "${_target_binary_dir}/${_hdr_file}")
                    endif()
                endif()
                list(APPEND _target_headers "${_hdr_file}")
            endforeach()
        endforeach()
    endif()
    list(REMOVE_DUPLICATES _target_headers)

    foreach(_source IN LISTS _sources)
        if(_source MATCHES "\\$<" OR NOT _source MATCHES "\\.(cpp|cc|cxx|c\\+\\+)$")
            continue()
        endif()
        if(NOT IS_ABSOLUTE "${_source}")
            if(EXISTS "${_target_source_dir}/${_source}")
                set(_source "${_target_source_dir}/${_source}")
            else()
                set(_source "${_target_binary_dir}/${_source}")
            endif()
        endif()
        if(NOT EXISTS "${_source}" OR IS_DIRECTORY "${_source}")
            continue()
        endif()
        set(_needs_stamp_dep FALSE)
        file(STRINGS "${_source}" _declares REGEX "Q_PLUGIN_METADATA")
        if(_declares)
            set(_needs_stamp_dep TRUE)
        else()
            file(STRINGS "${_source}" _moc_includes
                REGEX "^[ \t]*#[ \t]*include[ \t]+[\"<]([^\"<>]*/)?(moc_[^\"<>/]+\\.cpp|[^\"<>/]+\\.moc)[\">]")
            if(_moc_includes)
                get_filename_component(_source_dir "${_source}" DIRECTORY)
                set(_search_dirs
                    "${_source_dir}"
                    "${_target_source_dir}"
                    "${_target_binary_dir}"
                    ${_target_include_dirs})
                list(REMOVE_DUPLICATES _search_dirs)
                foreach(_inc_line IN LISTS _moc_includes)
                    set(_moc_subdir "")
                    set(_moc_stem "")
                    if(_inc_line MATCHES "[\"<]([^\"<>]*/)?moc_([^\"<>/]+)\\.cpp[\">]")
                        set(_moc_subdir "${CMAKE_MATCH_1}")
                        set(_moc_stem "${CMAKE_MATCH_2}")
                    elseif(_inc_line MATCHES "[\"<]([^\"<>]*/)?([^\"<>/]+)\\.moc[\">]")
                        set(_moc_subdir "${CMAKE_MATCH_1}")
                        set(_moc_stem "${CMAKE_MATCH_2}")
                    else()
                        continue()
                    endif()
                    set(_candidates)
                    foreach(_search_dir IN LISTS _search_dirs)
                        foreach(_ext IN ITEMS h hh hpp hxx)
                            list(APPEND _candidates "${_search_dir}/${_moc_subdir}${_moc_stem}.${_ext}")
                        endforeach()
                    endforeach()
                    foreach(_hdr_src IN LISTS _target_headers)
                        get_filename_component(_hdr_stem "${_hdr_src}" NAME_WLE)
                        if(_hdr_stem STREQUAL _moc_stem)
                            list(APPEND _candidates "${_hdr_src}")
                        endif()
                    endforeach()
                    list(REMOVE_DUPLICATES _candidates)
                    set(_found_candidate FALSE)
                    foreach(_hdr IN LISTS _candidates)
                        if(EXISTS "${_hdr}" AND NOT IS_DIRECTORY "${_hdr}")
                            set(_found_candidate TRUE)
                            file(STRINGS "${_hdr}" _hdr_declares REGEX "Q_PLUGIN_METADATA")
                            if(_hdr_declares)
                                set(_needs_stamp_dep TRUE)
                                break()
                            endif()
                        endif()
                    endforeach()
                    # Fail safe when no candidate header exists on disk.
                    if(NOT _found_candidate)
                        set(_needs_stamp_dep TRUE)
                    endif()
                    if(_needs_stamp_dep)
                        break()
                    endif()
                endforeach()
            endif()
        endif()
        if(_needs_stamp_dep)
            set_property(SOURCE "${_source}" TARGET_DIRECTORY ${target} APPEND PROPERTY OBJECT_DEPENDS "${_stamp_file}")
            set_property(SOURCE "${_source}" TARGET_DIRECTORY ${target} PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
        endif()
    endforeach()
endfunction()

# phosphor_write_abi_manifest(OUTPUT <file> [FOR <target>...] [REPOSITORIES <name>...])
#
# Writes a sorted, machine-readable ABI manifest to <file> with one line for
# each stamped Phosphor repository:
#
#   <repository> <major>.<minor> <digest>
#
# When FOR <target>... is given, lists every Phosphor repository in the link
# closure of those targets, including installed libraries. When FOR is omitted,
# lists every repository marked by phosphor_install_targets() in this build.
# REPOSITORIES keeps only the lines of the named repositories, by the name in
# the first column. A name that is not in the list stops the configure. Use it
# for a plugin that brings a library which its host does not have. No package
# of the host gives that capability, so the manifest must not ask for it.
# Packaging recipes read this file so package capabilities use the exact digest
# that AbiStamp checks at run time.
function(phosphor_write_abi_manifest)
    cmake_parse_arguments(arg "" "OUTPUT" "FOR;REPOSITORIES" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES OR NOT arg_OUTPUT)
        message(FATAL_ERROR
            "phosphor_write_abi_manifest: OUTPUT <file> [FOR <target>...] [REPOSITORIES <name>...], got: ${ARGN}")
    endif()
    foreach(_target IN LISTS arg_FOR)
        if(NOT TARGET "${_target}")
            message(FATAL_ERROR "phosphor_write_abi_manifest: ${_target} is not a target")
        endif()
    endforeach()
    get_filename_component(_output "${arg_OUTPUT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}")
    get_property(_id GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_COUNT)
    if(NOT _id)
        set(_id 0)
    endif()
    math(EXPR _next "${_id} + 1")
    set_property(GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_COUNT ${_next})
    set_property(GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${_id}_OUTPUT "${_output}")
    set_property(GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${_id}_FOR ${arg_FOR})
    set_property(GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${_id}_REPOSITORIES ${arg_REPOSITORIES})
    if(arg_FOR)
        cmake_language(EVAL CODE
            "cmake_language(DEFER CALL _phosphor_write_abi_manifest_read [[${_id}]])")
    endif()
    cmake_language(EVAL CODE
        "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _phosphor_write_abi_manifest_now [[${_id}]])")
endfunction()

function(_phosphor_write_abi_manifest_read id)
    get_property(_targets GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${id}_FOR)
    _phosphor_collect_repository_entries(_entries ${_targets})
    set_property(GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${id}_LOCAL "${_entries}")
endfunction()

function(_phosphor_write_abi_manifest_now id)
    get_property(_output GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${id}_OUTPUT)
    get_property(_targets GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${id}_FOR)
    set(_entries)
    if(_targets)
        _phosphor_collect_repository_entries(_entries ${_targets})
        get_property(_local GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${id}_LOCAL)
        if(_local)
            list(APPEND _entries ${_local})
        endif()
    else()
        get_property(_entries GLOBAL PROPERTY _PHOSPHOR_RECORDED_REPOSITORIES)
    endif()
    list(REMOVE_DUPLICATES _entries)
    list(SORT _entries)
    if(NOT _entries)
        message(FATAL_ERROR "phosphor_write_abi_manifest(${_output}): no stamped Phosphor repository found")
    endif()
    get_property(_repositories GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_${id}_REPOSITORIES)
    set(_names)
    set(_content "")
    foreach(_entry IN LISTS _entries)
        set(_digest_len 0)
        if(_entry MATCHES "^([^ ]+) ([^ ]+) ([0-9a-f]+)$")
            set(_name "${CMAKE_MATCH_1}")
            string(LENGTH "${CMAKE_MATCH_3}" _digest_len)
        endif()
        if(NOT _digest_len EQUAL 16)
            message(FATAL_ERROR "phosphor_write_abi_manifest(${_output}): repository entry \"${_entry}\" has no "
                                "16-hex-character ABI digest")
        endif()
        if(_name IN_LIST _names)
            message(FATAL_ERROR "phosphor_write_abi_manifest(${_output}): repository ${_name} appears at more than "
                                "one version or ABI digest: ${_entries}")
        endif()
        list(APPEND _names "${_name}")
        if(NOT _repositories OR _name IN_LIST _repositories)
            string(APPEND _content "${_entry}\n")
        endif()
    endforeach()
    foreach(_repository IN LISTS _repositories)
        if(NOT _repository IN_LIST _names)
            message(FATAL_ERROR "phosphor_write_abi_manifest(${_output}): REPOSITORIES names ${_repository}, which is "
                                "not one of: ${_names}")
        endif()
    endforeach()
    file(CONFIGURE OUTPUT "${_output}" CONTENT "${_content}")
endfunction()

# phosphor_install_abi_manifest(DESTINATION <dir> [FOR <target>...] [REPOSITORIES <name>...]
#                               [FILENAME <name>])
#
# Writes an ABI manifest with phosphor_write_abi_manifest() and installs it to
# <dir>/<name> (default FILENAME: phosphor-abi-manifest.txt). FOR and
# REPOSITORIES are those of phosphor_write_abi_manifest().
function(phosphor_install_abi_manifest)
    cmake_parse_arguments(arg "" "DESTINATION;FILENAME" "FOR;REPOSITORIES" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES OR NOT arg_DESTINATION)
        message(FATAL_ERROR
            "phosphor_install_abi_manifest: DESTINATION <dir> [FOR <target>...] [REPOSITORIES <name>...] "
            "[FILENAME <name>], got: ${ARGN}")
    endif()
    set(_filename "${arg_FILENAME}")
    if(NOT _filename)
        set(_filename "phosphor-abi-manifest.txt")
    endif()
    if(_filename MATCHES "[/\\\\]" OR _filename STREQUAL "." OR _filename STREQUAL "..")
        message(FATAL_ERROR "phosphor_install_abi_manifest: FILENAME \"${_filename}\" must be a plain file name")
    endif()
    get_property(_id GLOBAL PROPERTY _PHOSPHOR_ABI_MANIFEST_COUNT)
    if(NOT _id)
        set(_id 0)
    endif()
    set(_generated "${CMAKE_CURRENT_BINARY_DIR}/phosphor-abi-manifest-${_id}.txt")
    set(_for_args)
    if(arg_FOR)
        set(_for_args FOR ${arg_FOR})
    endif()
    if(arg_REPOSITORIES)
        list(APPEND _for_args REPOSITORIES ${arg_REPOSITORIES})
    endif()
    phosphor_write_abi_manifest(OUTPUT "${_generated}" ${_for_args})
    install(FILES "${_generated}" DESTINATION "${arg_DESTINATION}" RENAME "${_filename}")
endfunction()

# phosphor_install_targets(TARGETS <target>... [EXPORT <set>])
#
# The libraries and programs of a library. Developer install: the usual
# RUNTIME, LIBRARY and ARCHIVE destinations. Embedded: the shared libraries in
# the app's library directory with no development symlink, and no program or
# archive.
function(phosphor_install_targets)
    cmake_parse_arguments(arg "" "EXPORT" "TARGETS" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_TARGETS)
        message(FATAL_ERROR "phosphor_install_targets: TARGETS <target>... [EXPORT <set>], got: ${ARGN}")
    endif()
    _phosphor_install_dirs()
    foreach(_target IN LISTS arg_TARGETS)
        _phosphor_mark_repository(${_target})
    endforeach()
    set(_export)
    if(arg_EXPORT)
        set(_export EXPORT ${arg_EXPORT})
    endif()
    if(PHOSPHOR_EMBED_APP)
        # Only the shared libraries, once the app's targets show which it uses.
        # The export set still gets the targets, for the developer files that
        # phosphor_install_devel leaves out of the default install.
        foreach(_target IN LISTS arg_TARGETS)
            get_target_property(_type ${_target} TYPE)
            if(_type STREQUAL "SHARED_LIBRARY")
                set_target_properties(${_target} PROPERTIES INSTALL_RPATH "$ORIGIN")
                _phosphor_embed_record_target(LIBRARY ${_target} "${_phosphor_embed_libdir}")
            endif()
        endforeach()
        if(arg_EXPORT)
            install(TARGETS ${arg_TARGETS} ${_export}
                LIBRARY DESTINATION ${_phosphor_embed_libdir} EXCLUDE_FROM_ALL
                RUNTIME DESTINATION ${_phosphor_bindir} EXCLUDE_FROM_ALL
                ARCHIVE DESTINATION ${_phosphor_libdir} EXCLUDE_FROM_ALL)
        endif()
    else()
        install(TARGETS ${arg_TARGETS} ${_export}
            RUNTIME DESTINATION ${_phosphor_bindir}
            LIBRARY DESTINATION ${_phosphor_libdir}
            ARCHIVE DESTINATION ${_phosphor_libdir})
    endif()
endfunction()

# phosphor_install_devel(<install() arguments>)
#
# A file only a developer of another program needs: headers, export headers,
# CMake packages and export sets, shared QML modules, protocol XML, developer
# programs. The arguments are install()'s own. Embedded, the rule is left out of
# the default install.
function(phosphor_install_devel)
    if(NOT PHOSPHOR_EMBED_APP)
        install(${ARGN})
        return()
    endif()
    # EXCLUDE_FROM_ALL right after each DESTINATION <dir>: a TARGETS rule takes
    # it per artifact kind, and a DIRECTORY rule refuses it after a PATTERN.
    set(_args)
    set(_after_destination FALSE)
    foreach(_arg IN LISTS ARGN)
        list(APPEND _args "${_arg}")
        if(_after_destination)
            list(APPEND _args EXCLUDE_FROM_ALL)
            set(_after_destination FALSE)
        elseif(_arg STREQUAL "DESTINATION")
            set(_after_destination TRUE)
        endif()
    endforeach()
    install(${_args})
endfunction()

# phosphor_install_static_qml_module(<target> EXPORT <set>)
#
# A STATIC QML module (qt_add_qml_module(<target> ... STATIC)), so that a
# program that links an installed tree links the same static plugin as a
# program that adds the tree. Developer files only, as Qt documents for
# qt_query_qml_module():
#
# - The backing library and the plugin, as archives in the libdir, in the
#   export set <set>, with the object libraries that Qt links into them (the
#   resources, and the initializer that imports the plugin). The plugin keeps
#   the name that Qt gives it, <target>plugin, which the module's qmldir names
#   as its link target. The package config makes that name an alias of the
#   exported target, so a direct link and qt_import_qml_plugins() both work.
# - The qmldir, the type info and the QML files, below the import directory
#   that phosphor_static_qml_import_dir() gives. Not in Qt's QML directory:
#   the SHARED variant of the same module goes there where a library installs
#   one, and a program that loads that directory at run time must find a
#   plugin that it can load. A consumer that calls qt_import_qml_plugins()
#   adds the directory to the QT_QML_IMPORT_PATH of its program.
#
# The rules are made at the end of the calling directory, after Qt finalized
# the module. Embedded, they are left out of the default install.
function(phosphor_install_static_qml_module target)
    cmake_parse_arguments(arg "" "EXPORT" "" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_EXPORT)
        message(FATAL_ERROR "phosphor_install_static_qml_module: <target> EXPORT <set>, got: ${ARGN}")
    endif()
    get_target_property(_type ${target} TYPE)
    if(NOT _type STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR "phosphor_install_static_qml_module: ${target} is a ${_type}, not a STATIC QML module")
    endif()
    cmake_language(EVAL CODE
        "cmake_language(DEFER CALL _phosphor_install_static_qml_module_now [[${target}]] [[${arg_EXPORT}]])")
endfunction()

# phosphor_static_qml_import_dir(<var>)
#
# The import directory of the installed STATIC QML modules, relative to the
# install prefix.
function(phosphor_static_qml_import_dir out)
    _phosphor_install_dirs()
    set(${out} "${_phosphor_libdir}/phosphor-libs/qml" PARENT_SCOPE)
endfunction()

function(_phosphor_install_static_qml_module_now target export)
    _phosphor_install_dirs()
    qt_query_qml_module(${target}
        PLUGIN_TARGET _plugin
        TARGET_PATH _target_path
        QMLDIR _qmldir
        TYPEINFO _typeinfo
        QML_FILES _qml_files
        QML_FILES_DEPLOY_PATHS _qml_paths
        RESOURCES _resources
        RESOURCES_DEPLOY_PATHS _resource_paths
    )
    # The object libraries that Qt links into the backing library and the
    # plugin. Each is a plain entry of the link interface, beside the
    # $<TARGET_OBJECTS:...> that carries its objects to the final link.
    set(_objects)
    foreach(_owner IN ITEMS ${target} ${_plugin})
        get_target_property(_links ${_owner} INTERFACE_LINK_LIBRARIES)
        foreach(_link IN LISTS _links)
            if(TARGET "${_link}")
                get_target_property(_link_type "${_link}" TYPE)
                if(_link_type STREQUAL "OBJECT_LIBRARY")
                    list(APPEND _objects "${_link}")
                endif()
            endif()
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES _objects)
    phosphor_install_devel(TARGETS ${target} ${_plugin} ${_objects}
        EXPORT ${export}
        ARCHIVE DESTINATION ${_phosphor_libdir}
        OBJECTS DESTINATION ${_phosphor_libdir}/phosphor-libs
    )
    phosphor_static_qml_import_dir(_import_dir)
    set(_module_dir "${_import_dir}/${_target_path}")
    phosphor_install_devel(FILES "${_qmldir}" "${_typeinfo}" DESTINATION "${_module_dir}")
    _phosphor_install_qml_sources("${_module_dir}" _qml_files _qml_paths)
    _phosphor_install_qml_sources("${_module_dir}" _resources _resource_paths)
endfunction()

# _phosphor_install_qml_sources(<module dir> <files var> <deploy paths var>)
#
# Installs the QML files or the resources of a QML module, as
# qt_query_qml_module gives them, below <module dir> for the tools that read
# the files (qmllint, qmlls). A file has a deploy path below the module
# directory, unless the module gave it a prefix of its own: then the path is
# empty and the file is not installed. The deploy path also holds the alias of
# the file. The lists are passed by name, so that an empty path keeps its
# place.
function(_phosphor_install_qml_sources module_dir files_var paths_var)
    foreach(_file _path IN ZIP_LISTS ${files_var} ${paths_var})
        if(_path)
            cmake_path(GET _path PARENT_PATH _subdir)
            cmake_path(GET _path FILENAME _name)
            phosphor_install_devel(FILES "${_file}" DESTINATION "${module_dir}/${_subdir}" RENAME "${_name}")
        endif()
    endforeach()
endfunction()

# phosphor_install_qt_plugin(<target> <plugin type>)
#
# A Qt plugin a library ships, such as a Wayland shell integration. Developer
# install: in Qt's plugin directory. Embedded: in plugins/<plugin type> below
# the app's library directory, where it finds the libraries two levels up and
# PhosphorWayland::bundledPluginDirectory() finds it.
function(phosphor_install_qt_plugin target type)
    _phosphor_install_dirs()
    if(PHOSPHOR_EMBED_APP)
        set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN/../..")
        _phosphor_embed_record_target(PLUGIN ${target} "${_phosphor_embed_libdir}/plugins/${type}")
    else()
        install(TARGETS ${target} LIBRARY DESTINATION ${QT6_INSTALL_PLUGINS}/${type})
    endif()
endfunction()

# phosphor_install_seam_plugin(<target> SEAM <name>)
#
# A plugin of a seam of the suite, which PhosphorRegistry::PluginCatalog
# loads, such as a settings module or a bar widget. It installs in Qt's plugin
# directory, in phosphor-works/<name>, where the catalog of every app that
# hosts the seam finds it: KDE_INSTALL_QTPLUGINDIR when ECM set it, else
# QT6_INSTALL_PLUGINS. Its run path reaches the directory of the libraries it
# links: the app's library directory when PHOSPHOR_EMBED_APP is set (the
# libraries the plugin links are then installed as for a program of the app),
# else the libdir. It gets the ABI stamp (phosphor_stamp_seam_plugin).
#
# The dynamic loader reuses a library that the host has loaded already when
# its SONAME matches, whatever the run path says. The run path supplies only
# the libraries that the host has not loaded, and the stamp keeps a plugin of
# another ABI out.
function(phosphor_install_seam_plugin target)
    cmake_parse_arguments(arg "" "SEAM" "" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_SEAM)
        message(FATAL_ERROR "phosphor_install_seam_plugin: <target> SEAM <name>, got: ${target} ${ARGN}")
    endif()
    # The pattern PluginSeam names follow.
    if(NOT arg_SEAM MATCHES "^[A-Za-z0-9][A-Za-z0-9._-]*$")
        message(FATAL_ERROR "phosphor_install_seam_plugin(${target}): SEAM \"${arg_SEAM}\" is not a plain "
                            "directory name")
    endif()
    phosphor_stamp_seam_plugin(${target})
    _phosphor_install_dirs()
    if(DEFINED KDE_INSTALL_QTPLUGINDIR AND NOT KDE_INSTALL_QTPLUGINDIR STREQUAL "")
        set(_plugindir "${KDE_INSTALL_QTPLUGINDIR}")
    elseif(DEFINED QT6_INSTALL_PLUGINS AND NOT QT6_INSTALL_PLUGINS STREQUAL "")
        set(_plugindir "${QT6_INSTALL_PLUGINS}")
    else()
        message(FATAL_ERROR "phosphor_install_seam_plugin(${target}): neither KDE_INSTALL_QTPLUGINDIR nor "
                            "QT6_INSTALL_PLUGINS is set. Call find_package(Qt6) first.")
    endif()
    get_property(_suite GLOBAL PROPERTY PHOSPHOR_SUITE_DIRECTORY_NAME)
    set(_destination "${_plugindir}/${_suite}/${arg_SEAM}")
    if(PHOSPHOR_EMBED_APP)
        set(_libraries "${_phosphor_embed_libdir}")
    else()
        set(_libraries "${_phosphor_libdir}")
    endif()
    _phosphor_origin_rpath(_rpath "${_destination}" "${_libraries}")
    set_target_properties(${target} PROPERTIES INSTALL_RPATH "${_rpath}")
    if(PHOSPHOR_EMBED_APP)
        phosphor_install_embedded(FOR ${target})
    endif()
    install(TARGETS ${target} LIBRARY DESTINATION "${_destination}")
endfunction()

# phosphor_install_qml_module(<target> [EXPORT <set>])
#
# A SHARED QML module (qt_add_qml_module(<target> ... SHARED)), which a program
# loads at run time from a QML import directory and does not link. A program
# or a plugin that needs the C++ API of the module links the backing library
# <target>, and then shares its one copy of the module's types and state with
# the QML engine.
#
# - Developer install: the backing library in the libdir, in the export set
#   <set> when one is given, and the plugin, the qmldir and the type
#   information in Qt's QML directory, below the path of the module's URI.
# - Embedded: the backing library in the app's library directory, and the
#   plugin, the qmldir and the type information in qml/<path of the URI>
#   below it, when the app names the URI in phosphor_install_embedded
#   (QML_MODULES).
#
# The plugin finds the backing library and the libraries that it links through
# an $ORIGIN run path. The module's QML files and other resources are
# resources of the backing library, and the qmldir prefers them. The developer
# install also puts them beside the qmldir, for qmllint and qmlls.
function(phosphor_install_qml_module target)
    cmake_parse_arguments(arg "" "EXPORT" "" ${ARGN})
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "phosphor_install_qml_module: <target> [EXPORT <set>], got: ${ARGN}")
    endif()
    get_target_property(_type ${target} TYPE)
    if(NOT _type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "phosphor_install_qml_module: ${target} is a ${_type}, not a SHARED QML module")
    endif()
    qt_query_qml_module(${target}
        URI _uri
        PLUGIN_TARGET _plugin
        TARGET_PATH _path
        QMLDIR _qmldir
        TYPEINFO _typeinfo
        QML_FILES _qml_files
        QML_FILES_DEPLOY_PATHS _qml_deploy_paths
        RESOURCES _qml_resources
        RESOURCES_DEPLOY_PATHS _qml_resource_deploy_paths
    )
    if(NOT _plugin)
        message(FATAL_ERROR "phosphor_install_qml_module: ${target} has no plugin target")
    endif()
    get_property(_owner GLOBAL PROPERTY _PHOSPHOR_QML_MODULE_PLUGIN_${_uri})
    if(_owner)
        message(FATAL_ERROR "phosphor_install_qml_module: ${_owner} already installs the QML module ${_uri}")
    endif()
    set(_export)
    if(arg_EXPORT)
        set(_export EXPORT ${arg_EXPORT})
    endif()
    phosphor_install_targets(TARGETS ${target} ${_export})
    _phosphor_install_dirs()
    if(PHOSPHOR_EMBED_APP)
        set(_libdir "${_phosphor_embed_libdir}")
        set(_destination "${_phosphor_embed_libdir}/qml/${_path}")
    else()
        set(_libdir "${_phosphor_libdir}")
        set(_destination "${_phosphor_qmldir}/${_path}")
    endif()
    _phosphor_origin_rpath(_rpath "${_destination}" "${_libdir}")
    # The QML engine looks for lib<plugin>.so on Linux. An app's
    # KDECMakeSettings sets CMAKE_SHARED_MODULE_PREFIX to "", which would
    # leave the qmldir naming a file that the engine never finds.
    set_target_properties(${_plugin} PROPERTIES INSTALL_RPATH "${_rpath}" PREFIX "${CMAKE_SHARED_LIBRARY_PREFIX}")
    set_property(GLOBAL PROPERTY _PHOSPHOR_QML_MODULE_PLUGIN_${_uri} ${_plugin})
    if(PHOSPHOR_EMBED_APP)
        set_target_properties(${_plugin} PROPERTIES
            _PHOSPHOR_EMBED_DESTINATION "${_destination}"
            _PHOSPHOR_EMBED_QML_FILES "${_qmldir};${_typeinfo}")
    else()
        install(TARGETS ${_plugin} LIBRARY DESTINATION "${_destination}")
        install(FILES "${_qmldir}" "${_typeinfo}" DESTINATION "${_destination}")
        _phosphor_install_qml_sources("${_destination}" _qml_files _qml_deploy_paths)
        _phosphor_install_qml_sources("${_destination}" _qml_resources _qml_resource_deploy_paths)
    endif()
endfunction()

# _phosphor_origin_rpath(<var> <from> <to>)
#
# The $ORIGIN run path of a file installed in <from> that reaches <to>. Each
# directory is relative to the install prefix, or absolute.
function(_phosphor_origin_rpath out from to)
    foreach(_var IN ITEMS from to)
        if(NOT IS_ABSOLUTE "${${_var}}")
            set(${_var} "${CMAKE_INSTALL_PREFIX}/${${_var}}")
        endif()
    endforeach()
    file(RELATIVE_PATH _relative "${from}" "${to}")
    string(REGEX REPLACE "/+$" "" _relative "${_relative}")
    if(_relative)
        set(${out} "$ORIGIN/${_relative}" PARENT_SCOPE)
    else()
        set(${out} "$ORIGIN" PARENT_SCOPE)
    endif()
endfunction()

# phosphor_install_notice(<file> [RENAME <name>])
#
# A license notice of code compiled into a library. Developer install: in
# share/licenses/phosphor-libs. Embedded: in share/licenses/<app>.
function(phosphor_install_notice file)
    cmake_parse_arguments(arg "" "RENAME" "" ${ARGN})
    _phosphor_install_dirs()
    set(_rename)
    if(arg_RENAME)
        set(_rename RENAME ${arg_RENAME})
    endif()
    if(PHOSPHOR_EMBED_APP)
        _phosphor_embed_record_file("${file}" "${_phosphor_embed_licensedir}" ${arg_RENAME})
    else()
        install(FILES "${file}" DESTINATION ${_phosphor_datadir}/licenses/phosphor-libs ${_rename})
    endif()
endfunction()

# phosphor_install_app_data(<file>... SUBDIR <dir>)
#
# A file that the app's users read, such as the type definitions for scripts
# they write. Developer install: in share/<dir>. Embedded: in
# share/phosphor-works/<app>, with the libraries of its directory.
function(phosphor_install_app_data)
    cmake_parse_arguments(arg "" "SUBDIR" "" ${ARGN})
    if(NOT arg_SUBDIR OR NOT arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "phosphor_install_app_data: <file>... SUBDIR <dir>, got: ${ARGN}")
    endif()
    _phosphor_install_dirs()
    if(PHOSPHOR_EMBED_APP)
        foreach(_file IN LISTS arg_UNPARSED_ARGUMENTS)
            _phosphor_embed_record_file("${_file}" "${_phosphor_embed_datadir}")
        endforeach()
    else()
        install(FILES ${arg_UNPARSED_ARGUMENTS} DESTINATION ${_phosphor_datadir}/${arg_SUBDIR})
    endif()
endfunction()
