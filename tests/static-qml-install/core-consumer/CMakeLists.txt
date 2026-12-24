# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# A program outside the tree that uses only PhosphorIpcCore of an installed
# phosphor-libs. ../RunInstallTest.cmake configures it against a DESTDIR. The
# package must not look for QtQml, which such a program may not have.

cmake_minimum_required(VERSION 3.23)
project(PhosphorIpcCoreConsumer LANGUAGES CXX)

find_package(PhosphorIpc CONFIG REQUIRED COMPONENTS Core)
cmake_path(IS_PREFIX PHOSPHOR_EXPECTED_PREFIX "${PhosphorIpc_DIR}" NORMALIZE _from_prefix)
if(NOT _from_prefix)
    message(FATAL_ERROR "PhosphorIpc came from ${PhosphorIpc_DIR}, not from ${PHOSPHOR_EXPECTED_PREFIX}")
endif()
if(TARGET Qt6::Qml)
    message(FATAL_ERROR "find_package(PhosphorIpc COMPONENTS Core) found Qt6::Qml")
endif()

# An optional Qml on a machine without QtQml does not fail the package.
set(CMAKE_DISABLE_FIND_PACKAGE_Qt6Qml ON)
find_package(PhosphorIpc CONFIG REQUIRED COMPONENTS Core OPTIONAL_COMPONENTS Qml)
if(PhosphorIpc_Qml_FOUND OR NOT PhosphorIpc_Core_FOUND)
    message(FATAL_ERROR "PhosphorIpc_Qml_FOUND is '${PhosphorIpc_Qml_FOUND}' without Qt6::Qml")
endif()
# With QtQml, the optional component is there.
unset(CMAKE_DISABLE_FIND_PACKAGE_Qt6Qml)
find_package(PhosphorIpc CONFIG REQUIRED COMPONENTS Core OPTIONAL_COMPONENTS Qml)
if(NOT PhosphorIpc_Qml_FOUND OR NOT TARGET Qt6::Qml)
    message(FATAL_ERROR "PhosphorIpc_Qml_FOUND is '${PhosphorIpc_Qml_FOUND}' with Qt6::Qml")
endif()

add_executable(ipc_core main.cpp)
target_link_libraries(ipc_core PRIVATE PhosphorIpc::PhosphorIpcCore)
