// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIdentity/ScreenId.h>
#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorIdentity/WindowId.h>

#include <QString>
#include <QTest>

#include <array>
#include <utility>

using namespace PhosphorIdentity;

class TestPhosphorIdentityBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void windowId_sameWindowInstance_64()
    {
        const std::array<QString, 4> lhs = {
            QStringLiteral("org.kde.konsole|{11111111-2222-3333-4444-555555555555}"),
            QStringLiteral("firefox|{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}"),
            QStringLiteral("code|{99999999-8888-7777-6666-555555555555}"),
            QStringLiteral("bare-window-id"),
        };
        const std::array<QString, 4> rhs = {
            QStringLiteral("konsole|{11111111-2222-3333-4444-555555555555}"),
            QStringLiteral("org.mozilla.firefox|{aaaaaaaa-bbbb-cccc-dddd-ffffffffffff}"),
            QStringLiteral("code-oss|{99999999-8888-7777-6666-555555555555}"),
            QStringLiteral("bare-window-id-other"),
        };
        int matches = 0;
        QBENCHMARK {
            int count = 0;
            for (int r = 0; r < 16; ++r) {
                for (int i = 0; i < 4; ++i) {
                    if (WindowId::sameWindowInstance(lhs[i], rhs[i])) {
                        ++count;
                    }
                }
            }
            matches = count;
        }
        QCOMPARE(matches, 32);
    }

    void windowId_normalizeAppId_64()
    {
        const std::array<std::pair<QString, QString>, 4> inputs = {{
            {QStringLiteral("org.kde.konsole"), QStringLiteral("konsole")},
            {QStringLiteral("  Org.Mozilla.Firefox  "), QStringLiteral("Navigator firefox")},
            {QString(), QStringLiteral("my app SomeWindowClass")},
            {QString(), QStringLiteral("alacritty")},
        }};
        qsizetype totalLen = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int r = 0; r < 16; ++r) {
                for (const auto& [desktop, cls] : inputs) {
                    acc += WindowId::normalizeAppId(desktop, cls).size();
                }
            }
            totalLen = acc;
        }
        QVERIFY(totalLen > 0);
    }

    void windowId_deriveShortName_64()
    {
        const std::array<QString, 4> inputs = {
            QStringLiteral("firefox"),
            QStringLiteral("org.kde.dolphin"),
            QStringLiteral("com.example.tool."),
            QStringLiteral("alacritty"),
        };
        qsizetype totalLen = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int r = 0; r < 16; ++r) {
                for (const QString& s : inputs) {
                    acc += WindowId::deriveShortName(s).size();
                }
            }
            totalLen = acc;
        }
        QVERIFY(totalLen > 0);
    }

    void virtualScreenId_extractAndCrossing_64()
    {
        const std::array<QString, 4> a = {
            QStringLiteral("DEL:U2720Q:123456/vs:0"),
            QStringLiteral("DEL:U2720Q:123456/vs:1"),
            QStringLiteral("LG:27GP950:987654"),
            QStringLiteral("SAM:Odyssey:555555/vs:2"),
        };
        const std::array<QString, 4> b = {
            QStringLiteral("DEL:U2720Q:123456/vs:1"),
            QStringLiteral("DEL:U2720Q:123456"),
            QStringLiteral("DEL:U2720Q:123456"),
            QStringLiteral("SAM:Odyssey:555555/vs:3"),
        };
        int sum = 0;
        QBENCHMARK {
            int acc = 0;
            for (int r = 0; r < 16; ++r) {
                for (int i = 0; i < 4; ++i) {
                    acc += VirtualScreenId::extractIndex(a[i]);
                    if (VirtualScreenId::isVirtualScreenCrossing(a[i], b[i])) {
                        acc += 10;
                    }
                    if (VirtualScreenId::samePhysical(a[i], b[i])) {
                        ++acc;
                    }
                }
            }
            sum = acc;
        }
        QVERIFY(sum > 0);
    }

    void screenId_buildBaseId_64()
    {
        const QString manuf = QStringLiteral("DEL");
        const QString model = QStringLiteral("U2720Q");
        const QString serial = QStringLiteral("115107");
        const QString hexSerial = QStringLiteral("0x0001C1A3");
        qsizetype totalLen = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int r = 0; r < 64; ++r) {
                acc += ScreenId::buildBaseId(manuf, model, serial).size();
                acc += ScreenId::normalizeHexSerial(hexSerial).size();
                acc += VirtualScreenId::make(manuf, r % 4).size();
            }
            totalLen = acc;
        }
        QVERIFY(totalLen > 0);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIdentityBenchmark)

#include "test_identity_benchmark.moc"
