# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
add_library(stamp_core SHARED core.cpp)
target_include_directories(stamp_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
phosphor_install_targets(TARGETS stamp_core)
