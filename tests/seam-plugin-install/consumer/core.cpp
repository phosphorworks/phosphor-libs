// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A library that the seam plugin links, so the plugin needs a run path.

#include <QtGlobal>

Q_DECL_EXPORT int seamConsumerCore()
{
    return 42;
}
