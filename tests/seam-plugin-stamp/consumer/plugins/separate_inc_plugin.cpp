// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "separate_inc_plugin.h"

#include "PublicApi.h"

int SeparateIncPlugin::answer() const
{
    return publicApiAnswer();
}

#include "moc_separate_inc_plugin.cpp"
