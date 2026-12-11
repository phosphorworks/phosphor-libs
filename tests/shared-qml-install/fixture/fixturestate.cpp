// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "fixturestate.h"

namespace {
int s_value = 0;
}

void FixtureState::setValue(int value)
{
    s_value = value;
}

int FixtureState::value() const
{
    return s_value;
}
