// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "included_moc_plugin.h"

#include "PublicApi.h"

int IncludedMocPlugin::answer() const
{
    return publicApiAnswer();
}

#include "moc_included_moc_plugin.cpp"
