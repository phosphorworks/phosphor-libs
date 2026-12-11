// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A library linked with mold, for the catalog test. The test calls this
// function, so the library stays in the test's dependencies and is loaded.

__attribute__((visibility("default"))) int phosphorRegistryTestMoldNotes()
{
    return 7;
}
