# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# A STATIC library that the seam plugin links, with the license notice of what
# it compiles in. An embedded install has the notice: the library is in the
# plugin.

add_library(seam_consumer_static STATIC static.cpp)
set_target_properties(seam_consumer_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(seam_consumer_static PUBLIC Qt6::Core)
phosphor_install_notice("${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt" RENAME LICENSE.SeamStatic)
