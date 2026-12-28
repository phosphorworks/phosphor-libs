// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "header_plugin.h"

#include "PublicApi.h"

int HeaderPlugin::answer() const
{
    return publicApiAnswer();
}
