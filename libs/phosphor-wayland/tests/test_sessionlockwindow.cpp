// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "../src/qpa/sessionlockwindow.h"

#include <QTest>
#include <QtWaylandClient/private/qwaylandshellsurface_p.h>

using PhosphorWayland::SessionLockWindow;

class TestSessionLockWindow : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void doesNotCommitSurfaceRoleBeforeFirstAck();
};

void TestSessionLockWindow::doesNotCommitSurfaceRoleBeforeFirstAck()
{
    SessionLockWindow window(nullptr, nullptr);
    QVERIFY(!window.isValid());

    const QtWaylandClient::QWaylandShellSurface* base = &window;
    QVERIFY(!base->isExposed());
#if defined(PHOSPHOR_WAYLAND_HAS_COMMIT_SURFACE_ROLE)
    // ext-session-lock-v1 forbids committing a lock surface before the first
    // ack_configure. QWaylandWindow::initWindow() must skip the initial commit.
    QCOMPARE(base->commitSurfaceRole(), false);
#else
    QSKIP("QWaylandShellSurface::commitSurfaceRole() is not available in this Qt version");
#endif
}

QTEST_MAIN(TestSessionLockWindow)
#include "test_sessionlockwindow.moc"
