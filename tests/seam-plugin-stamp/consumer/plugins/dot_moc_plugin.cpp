// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "dot_moc_plugin.h"

#include "PublicApi.h"

int DotMocPlugin::answer() const
{
    return publicApiAnswer();
}

#include "dot_moc_plugin.moc"
