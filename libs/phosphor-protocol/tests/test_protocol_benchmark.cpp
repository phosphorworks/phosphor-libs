// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorProtocol/AutotileTypes.h>
#include <PhosphorProtocol/BridgeTypes.h>
#include <PhosphorProtocol/ClientHelpers.h>
#include <PhosphorProtocol/DragTypes.h>
#include <PhosphorProtocol/Registration.h>
#include <PhosphorProtocol/ServiceConstants.h>
#include <PhosphorProtocol/WindowTypeEnum.h>
#include <PhosphorProtocol/WindowTypes.h>

#include <QByteArray>
#include <QString>
#include <QTest>

using namespace PhosphorProtocol;

class TestProtocolBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void toWireString_dragBypassReason_64()
    {
        static constexpr DragBypassReason reasons[4] = {
            DragBypassReason::EngineOwnedScreen,
            DragBypassReason::SnappingDisabled,
            DragBypassReason::ContextDisabled,
            DragBypassReason::LayoutSuppressed,
        };
        QBENCHMARK {
            qsizetype totalLen = 0;
            for (int i = 0; i < 64; ++i) {
                totalLen += toWireString(reasons[i & 3]).size();
            }
            Q_UNUSED(totalLen);
        }
    }

    void bypassReasonFromWireString_64()
    {
        const QString inputs[5] = {
            QString(),
            QStringLiteral("autotile_screen"),
            QStringLiteral("snapping_disabled"),
            QStringLiteral("context_disabled"),
            QStringLiteral("layout_suppressed"),
        };
        QBENCHMARK {
            int acc = 0;
            for (int i = 0; i < 64; ++i) {
                acc += static_cast<int>(bypassReasonFromWireString(inputs[i % 5]));
            }
            Q_UNUSED(acc);
        }
    }

    void envSwitchEnabled_set_64()
    {
        qputenv("PHOSPHOR_BENCH_SWITCH", QByteArrayLiteral(" 1 "));
        QBENCHMARK {
            int hits = 0;
            for (int i = 0; i < 64; ++i) {
                hits += Service::envSwitchEnabled("PHOSPHOR_BENCH_SWITCH") ? 1 : 0;
            }
            Q_UNUSED(hits);
        }
        qunsetenv("PHOSPHOR_BENCH_SWITCH");
    }

    void daemonClient_construct_64()
    {
        // Warm up sessionBus() once before timing construction overhead.
        auto warm = daemonClient();
        Q_UNUSED(warm);
        QBENCHMARK {
            qsizetype acc = 0;
            for (int i = 0; i < 64; ++i) {
                auto client = daemonClient();
                acc += client.service().size();
            }
            Q_UNUSED(acc);
        }
    }

    void registerWireTypes_repeat_16()
    {
        registerWireTypes();
        QBENCHMARK {
            for (int i = 0; i < 16; ++i) {
                registerWireTypes();
            }
        }
    }

    void validationError_validBatch_64()
    {
        TileRequestEntry tile;
        tile.windowId = QStringLiteral("org.example.app|uuid-1");
        tile.screenId = QStringLiteral("DP-1/vs:0");
        tile.x = 0;
        tile.y = 0;
        tile.width = 1280;
        tile.height = 720;
        tile.stacking = QStringLiteral("lastOnTop");
        tile.scrollEdge = QStringLiteral("right");

        DragOutcome outcome;
        outcome.action = DragOutcome::ApplySnap;
        outcome.windowId = tile.windowId;
        outcome.zoneId = QStringLiteral("zone-1");
        outcome.width = 1280;
        outcome.height = 720;

        BridgeRegistrationResult reg;
        reg.apiVersion = QStringLiteral("11");
        reg.bridgeName = QStringLiteral("host");
        reg.sessionId = QStringLiteral("sess-1");

        QBENCHMARK {
            int ok = 0;
            for (int i = 0; i < 64; ++i) {
                ok += tile.validationError().isEmpty() ? 1 : 0;
                ok += outcome.validationError().isEmpty() ? 1 : 0;
                ok += reg.validationError().isEmpty() ? 1 : 0;
            }
            Q_UNUSED(ok);
        }
    }
};

QTEST_GUILESS_MAIN(TestProtocolBenchmark)
#include "test_protocol_benchmark.moc"
