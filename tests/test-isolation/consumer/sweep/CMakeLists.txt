# SPDX-FileCopyrightText: 2026 Phosphor Works Team
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# A tests directory that phosphor_apply_directory_test_isolation() isolates.
add_executable(fake_swept ../fake_gtest.cpp)
add_test(NAME fake_swept COMMAND fake_swept --check fake_swept)
phosphor_apply_directory_test_isolation(SOCKET_VARIABLES EXAMPLE_HOST_SOCKET)
phosphor_append_test_environment(fake_swept "PHOSPHOR_KEPT=1")
