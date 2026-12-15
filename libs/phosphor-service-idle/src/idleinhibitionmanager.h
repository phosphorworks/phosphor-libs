// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

// Internal (not installed) QObject adapter over IdleStore's reference-counted
// idle-inhibition slot map. Kept for unit-test coverage of edge-only
// inhibitedChanged semantics without a compositor.

#include <PhosphorServiceIdle/IdleStore.h>

#include <QObject>

namespace PhosphorServiceIdle {

class IdleInhibitionManager : public QObject
{
    Q_OBJECT

public:
    explicit IdleInhibitionManager(QObject* parent = nullptr);
    ~IdleInhibitionManager() override;

    /// Acquire an inhibition. Returns a cookie to release it with; cookies are
    /// unique and never reused within a process lifetime (so a released cookie
    /// can never collide with a live one).
    int inhibit();

    /// Release a previously acquired inhibition. Returns true if @p cookie was
    /// held; a no-op returning false for an unknown or already-released cookie.
    bool release(int cookie);

    [[nodiscard]] bool isInhibited() const;
    /// Number of inhibitions currently held.
    [[nodiscard]] int activeCount() const;

Q_SIGNALS:
    /// Emitted only on the edges: false to true when the first cookie is acquired,
    /// true to false when the last is released.
    void inhibitedChanged(bool inhibited);

private:
    IdleStore m_store;
    bool m_lastNotifiedInhibited = false;
};

} // namespace PhosphorServiceIdle
