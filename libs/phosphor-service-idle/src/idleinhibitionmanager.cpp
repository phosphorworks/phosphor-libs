// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "idleinhibitionmanager.h"

namespace PhosphorServiceIdle {

IdleInhibitionManager::IdleInhibitionManager(QObject* parent)
    : QObject(parent)
{
}

IdleInhibitionManager::~IdleInhibitionManager() = default;

int IdleInhibitionManager::inhibit()
{
    const IdleInhibitResult res = m_store.inhibit();
    if (!res.accepted) {
        return 0;
    }
    if (res.inhibitedChanged && m_store.isInhibited() != m_lastNotifiedInhibited) {
        m_lastNotifiedInhibited = m_store.isInhibited();
        Q_EMIT inhibitedChanged(m_lastNotifiedInhibited);
    }
    return res.cookie;
}

bool IdleInhibitionManager::release(int cookie)
{
    const IdleInhibitResult res = m_store.releaseCookie(cookie);
    if (!res.accepted) {
        return false;
    }
    if (res.inhibitedChanged && m_store.isInhibited() != m_lastNotifiedInhibited) {
        m_lastNotifiedInhibited = m_store.isInhibited();
        Q_EMIT inhibitedChanged(m_lastNotifiedInhibited);
    }
    return true;
}

bool IdleInhibitionManager::isInhibited() const
{
    return m_store.isInhibited();
}

int IdleInhibitionManager::activeCount() const
{
    return static_cast<int>(m_store.activeInhibitionCount());
}

} // namespace PhosphorServiceIdle
