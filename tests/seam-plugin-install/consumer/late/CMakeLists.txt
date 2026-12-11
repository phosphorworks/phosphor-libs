# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# A library that the closure probe links, defined after the probe's stamp call.

add_library(seam_consumer_late SHARED late.cpp)
target_link_libraries(seam_consumer_late PUBLIC Qt6::Core)
phosphor_install_targets(TARGETS seam_consumer_late)
