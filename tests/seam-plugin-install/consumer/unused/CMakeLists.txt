# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# A STATIC library that no plugin links. An embedded install has no notice of
# it.

add_library(seam_consumer_unused STATIC unused.cpp)
target_link_libraries(seam_consumer_unused PUBLIC Qt6::Core)
phosphor_install_notice("${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt" RENAME LICENSE.SeamUnused)
