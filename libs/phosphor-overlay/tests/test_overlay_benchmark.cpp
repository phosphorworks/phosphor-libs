// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorOverlay/PhosphorOverlay.h>

#include <PhosphorLayer/Role.h>
#include <PhosphorShellPatterns/Patterns.h>

#include <QString>
#include <QTest>

#include <array>
#include <cstddef>
#include <cstdint>

using namespace PhosphorOverlay;

class OverlayBenchmarkTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void stateLookupBurst()
    {
        ShellHost host;
        const std::array<QString, 4> ids = {
            QStringLiteral("DP-1"),
            QStringLiteral("DP-2"),
            QStringLiteral("HDMI-A-1"),
            QStringLiteral("eDP-1"),
        };
        for (const QString& id : ids) {
            (void)host.getOrCreateStateFor(id);
        }
        host.markFailure(ids[3]);

        uint64_t hits = 0;
        QBENCHMARK {
            uint64_t iterHits = 0;
            for (int i = 0; i < 10000; ++i) {
                const QString& id = ids[static_cast<std::size_t>(i & 3)];
                iterHits += host.stateFor(id) != nullptr ? 1u : 0u;
                iterHits += host.hasState(id) ? 1u : 0u;
                iterHits += host.hasFailure(id) ? 1u : 0u;
            }
            hits = iterHits;
        }
        QCOMPARE(hits, uint64_t(22500));
    }

    void storeHandleLookupBurst()
    {
        ShellHost host;
        const std::array<QString, 4> ids = {
            QStringLiteral("DP-1"),
            QStringLiteral("DP-2"),
            QStringLiteral("HDMI-A-1"),
            QStringLiteral("eDP-1"),
        };
        std::array<ShellHandle, 4> handles{};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            (void)host.getOrCreateStateFor(ids[i]);
            handles[i] = host.handleFor(ids[i]);
        }

        const OverlayShellStore& store = host.store();
        const ShellHandle* volatile handlePtr = handles.data();
        uint64_t hits = 0;
        QBENCHMARK {
            uint64_t iterHits = 0;
            const ShellHandle* base = handlePtr;
            for (int i = 0; i < 10000; ++i) {
                const ShellHandle h = base[i & 3];
                iterHits += store.stateFor(h) != nullptr ? 1u : 0u;
                iterHits += store.isValid(h) ? 1u : 0u;
            }
            hits = iterHits;
        }
        QCOMPARE(hits, uint64_t(20000));
    }

    void screenIdsScanBurst()
    {
        ShellHost host;
        host.getOrCreateStateFor(QStringLiteral("DP-1"));
        host.getOrCreateStateFor(QStringLiteral("DP-2"));
        host.getOrCreateStateFor(QStringLiteral("HDMI-A-1"));
        host.getOrCreateStateFor(QStringLiteral("eDP-1"));
        host.markFailure(QStringLiteral("DP-2"));
        host.markFailure(QStringLiteral("eDP-1"));

        uint64_t count = 0;
        QBENCHMARK {
            uint64_t iterCount = 0;
            for (int i = 0; i < 1000; ++i) {
                iterCount += static_cast<uint64_t>(host.screenIds().size());
                iterCount += static_cast<uint64_t>(host.failureScreenIds().size());
            }
            count = iterCount;
        }
        QCOMPARE(count, uint64_t(6000));
    }

    void makePerInstanceRoleBurst()
    {
        const auto base = PhosphorShellPatterns::Hud().withScopePrefix(QStringLiteral("phosphor-overlay"));
        const QString screenId = QStringLiteral("DP-1");
        uint64_t totalLen = 0;
        QBENCHMARK {
            uint64_t iterLen = 0;
            for (quint64 i = 0; i < 1000; ++i) {
                const auto role = makePerInstanceRole(base, screenId, i);
                iterLen += static_cast<uint64_t>(role.scopePrefix.size());
            }
            totalLen = iterLen;
        }
        QVERIFY(totalLen > 20000);
    }
};

QTEST_GUILESS_MAIN(OverlayBenchmarkTest)
#include "test_overlay_benchmark.moc"
