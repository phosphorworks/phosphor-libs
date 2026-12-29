// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayoutApi/LayoutId.h>
#include <PhosphorLayoutApi/ModeId.h>

#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QStringView>
#include <QTest>

namespace LayoutId = PhosphorLayout::LayoutId;
namespace ModeId = PhosphorLayout::ModeId;

class TestLayoutId : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void modeIdConstantsAndValidation()
    {
        QCOMPARE(QString(ModeId::Snapping), QStringLiteral("snapping"));
        QCOMPARE(QString(ModeId::Autotile), QStringLiteral("autotile"));
        QCOMPARE(QString(ModeId::Scrolling), QStringLiteral("scrolling"));

        // Valid mode ids: [a-z0-9][a-z0-9-]*
        QVERIFY(ModeId::isValid(ModeId::Snapping));
        QVERIFY(ModeId::isValid(ModeId::Autotile));
        QVERIFY(ModeId::isValid(ModeId::Scrolling));
        QVERIFY(PhosphorLayout::isValidModeId(QStringLiteral("monocle")));
        QVERIFY(PhosphorLayout::isValidModeId(QStringLiteral("a")));
        QVERIFY(PhosphorLayout::isValidModeId(QStringLiteral("0")));
        QVERIFY(PhosphorLayout::isValidModeId(QStringLiteral("paper-wm-2")));
        QVERIFY(LayoutId::isValidModeId(QStringView(u"tabbed-stack")));
        QVERIFY(LayoutId::isValidModeId(QLatin1StringView("mode-1")));

        // Invalid mode ids (QString / QStringView)
        QVERIFY(!ModeId::isValid(QString()));
        QVERIFY(!ModeId::isValid(QStringView{}));
        QVERIFY(!ModeId::isValid(QStringLiteral("-leading-hyphen")));
        QVERIFY(!ModeId::isValid(QStringLiteral("UpperCase")));
        QVERIFY(!ModeId::isValid(QStringLiteral("has_underscore")));
        QVERIFY(!ModeId::isValid(QStringLiteral("has:colon")));
        QVERIFY(!ModeId::isValid(QStringLiteral("has space")));
        QVERIFY(!ModeId::isValid(QStringLiteral("dot.id")));
        QVERIFY(!ModeId::isValid(QStringLiteral("slash/id")));
        QVERIFY(!ModeId::isValid(QStringLiteral("caf\u00E9")));

        // Invalid mode ids (QLatin1StringView, including default-constructed null data)
        QVERIFY(!ModeId::isValid(QLatin1StringView{}));
        QVERIFY(!ModeId::isValid(QLatin1StringView("")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("-leading-hyphen")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("UpperCase")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("has_underscore")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("has:colon")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("has space")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("dot.id")));
        QVERIFY(!ModeId::isValid(QLatin1StringView("slash/id")));
    }

    void genericPrefixConstructionAndParsing()
    {
        const QString monocleId = LayoutId::makePrefixed(QStringLiteral("monocle"), QStringLiteral("focus"));
        QCOMPARE(monocleId, QStringLiteral("monocle:focus"));
        QVERIFY(LayoutId::hasModePrefix(monocleId));
        QVERIFY(LayoutId::hasModePrefix(monocleId, QStringView(u"monocle")));
        QVERIFY(LayoutId::hasModePrefix(monocleId, QLatin1StringView("monocle")));
        QVERIFY(!LayoutId::hasModePrefix(monocleId, ModeId::Autotile));
        QCOMPARE(LayoutId::prefixOf(monocleId), QStringLiteral("monocle"));
        QCOMPARE(LayoutId::prefixOfView(monocleId), QStringView(u"monocle"));
        QCOMPARE(LayoutId::payloadOf(monocleId), QStringLiteral("focus"));
        QCOMPARE(LayoutId::payloadOfView(monocleId), QStringView(u"focus"));
        QCOMPARE(LayoutId::modeIdForLayoutId(monocleId), QStringLiteral("monocle"));
        QCOMPARE(LayoutId::modeIdForLayoutIdView(monocleId), QStringView(u"monocle"));

        // All four makePrefixed overloads on valid inputs
        QCOMPARE(LayoutId::makePrefixed(QStringView(u"monocle"), QStringView(u"focus")),
                 QStringLiteral("monocle:focus"));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView("monocle"), QStringView(u"focus")),
                 QStringLiteral("monocle:focus"));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView("monocle"), QLatin1StringView("focus")),
                 QStringLiteral("monocle:focus"));
        QCOMPARE(LayoutId::makePrefixed(QStringView(u"monocle"), QLatin1StringView("focus")),
                 QStringLiteral("monocle:focus"));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView("monocle"), QLatin1StringView{}), QStringLiteral("monocle:"));
        QCOMPARE(LayoutId::makePrefixed(QStringView(u"monocle"), QLatin1StringView{}), QStringLiteral("monocle:"));
        QCOMPARE(LayoutId::makePrefixed(ModeId::Autotile, {}), QStringLiteral("autotile:"));
        QCOMPARE(LayoutId::makePrefixed(QStringView(QStringLiteral("monocle")), {}), QStringLiteral("monocle:"));

        // Bare prefix (empty payload) round-trips cleanly
        const QString bareMonocle = LayoutId::makePrefixed(QStringLiteral("monocle"));
        QCOMPARE(bareMonocle, QStringLiteral("monocle:"));
        QVERIFY(LayoutId::hasModePrefix(bareMonocle));
        QVERIFY(LayoutId::hasModePrefix(bareMonocle, QLatin1StringView("monocle")));
        QCOMPARE(LayoutId::prefixOf(bareMonocle), QStringLiteral("monocle"));
        QCOMPARE(LayoutId::payloadOf(bareMonocle), QString());
        QVERIFY(LayoutId::payloadOfView(bareMonocle).isEmpty());
        QCOMPARE(LayoutId::modeIdForLayoutId(bareMonocle), QStringLiteral("monocle"));
        QCOMPARE(LayoutId::modeIdForLayoutIdView(bareMonocle), QStringView(u"monocle"));

        // Colons inside payload are preserved verbatim
        const QString nested = LayoutId::makePrefixed(QLatin1StringView("tabbed-2"), QStringLiteral("group:main:1"));
        QCOMPARE(nested, QStringLiteral("tabbed-2:group:main:1"));
        QCOMPARE(LayoutId::prefixOf(nested), QStringLiteral("tabbed-2"));
        QCOMPARE(LayoutId::payloadOf(nested), QStringLiteral("group:main:1"));
        QCOMPARE(LayoutId::modeIdForLayoutId(nested), QStringLiteral("tabbed-2"));
        QCOMPARE(LayoutId::modeIdForLayoutIdView(nested), QStringView(u"tabbed-2"));

        // Invalid modeId rejected across all four makePrefixed overloads (including null QLatin1StringView{})
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("invalid modeId")));
        QCOMPARE(LayoutId::makePrefixed(QStringView(u"BAD"), QStringView(u"payload")), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("invalid modeId")));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView("-bad"), QStringView(u"payload")), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("invalid modeId")));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView("-bad"), QLatin1StringView("payload")), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("invalid modeId")));
        QCOMPARE(LayoutId::makePrefixed(QStringView(u"BAD"), QLatin1StringView("payload")), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("invalid modeId")));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView{}, QStringView(u"payload")), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("invalid modeId")));
        QCOMPARE(LayoutId::makePrefixed(QLatin1StringView{}, QLatin1StringView("payload")), QString());
    }

    void unprefixedAndMalformedPrefixes()
    {
        // Unprefixed UUID defaults to snapping
        const QString uuid = QStringLiteral("{11111111-2222-3333-4444-555555555555}");
        QVERIFY(!LayoutId::hasModePrefix(uuid));
        QVERIFY(LayoutId::prefixOf(uuid).isEmpty());
        QCOMPARE(LayoutId::payloadOf(uuid), uuid);
        QCOMPARE(LayoutId::modeIdForLayoutId(uuid), QString(ModeId::Snapping));
        QCOMPARE(LayoutId::modeIdForLayoutIdView(uuid), QStringView(u"snapping"));

        // Plain token defaults to snapping
        const QString plain = QStringLiteral("none");
        QVERIFY(!LayoutId::hasModePrefix(plain));
        QCOMPARE(LayoutId::payloadOf(plain), plain);
        QCOMPARE(LayoutId::modeIdForLayoutId(plain), QString(ModeId::Snapping));
        QCOMPARE(LayoutId::modeIdForLayoutIdView(plain), QStringView(u"snapping"));

        // Empty id has no prefix and empty modeId
        QVERIFY(!LayoutId::hasModePrefix(QString()));
        QVERIFY(LayoutId::prefixOf(QString()).isEmpty());
        QVERIFY(LayoutId::payloadOf(QString()).isEmpty());
        QVERIFY(LayoutId::modeIdForLayoutId(QString()).isEmpty());
        QVERIFY(LayoutId::modeIdForLayoutIdView(QStringView{}).isEmpty());

        // Strings with invalid prefix before ':' (e.g. EDID or uppercase) are not mode-prefixed
        const QString edid = QStringLiteral("DEL:U2720Q:ABC123");
        QVERIFY(!LayoutId::hasModePrefix(edid));
        QVERIFY(LayoutId::prefixOf(edid).isEmpty());
        QCOMPARE(LayoutId::payloadOf(edid), edid);
        QCOMPARE(LayoutId::modeIdForLayoutId(edid), QString(ModeId::Snapping));
        QCOMPARE(LayoutId::modeIdForLayoutIdView(edid), QStringView(u"snapping"));

        const QString leadingColon = QStringLiteral(":payload");
        QVERIFY(!LayoutId::hasModePrefix(leadingColon));
        QVERIFY(LayoutId::prefixOf(leadingColon).isEmpty());
        QCOMPARE(LayoutId::payloadOf(leadingColon), leadingColon);

        QVERIFY(!LayoutId::hasModePrefix(QStringLiteral("monocle:focus"), QStringView(u"INVALID")));
    }

    void legacyHelpersPreserved()
    {
        const QString autotileBsp = LayoutId::makeAutotileId(QStringLiteral("bsp"));
        QCOMPARE(autotileBsp, QStringLiteral("autotile:bsp"));
        QVERIFY(LayoutId::isAutotile(autotileBsp));
        QCOMPARE(LayoutId::extractAlgorithmId(autotileBsp), QStringLiteral("bsp"));
        QCOMPARE(LayoutId::extractAlgorithmIdView(autotileBsp), QStringView(u"bsp"));
        QCOMPARE(LayoutId::modeIdForLayoutId(autotileBsp), QString(ModeId::Autotile));

        const QString bareAutotile = LayoutId::makeAutotileId(QString());
        QCOMPARE(bareAutotile, QStringLiteral("autotile:"));
        QVERIFY(LayoutId::isAutotile(bareAutotile));
        QCOMPARE(LayoutId::extractAlgorithmId(bareAutotile), QString());
        QVERIFY(LayoutId::extractAlgorithmIdView(bareAutotile).isEmpty());

        const QString bareScroll = LayoutId::makeScrollingId(QString());
        QCOMPARE(bareScroll, QString(LayoutId::ScrollingId));
        QVERIFY(LayoutId::isScrolling(bareScroll));
        QVERIFY(LayoutId::isScrollingFamily(bareScroll));
        QCOMPARE(LayoutId::extractTemplateId(bareScroll), QString());

        const QString tmplUuid = QStringLiteral("{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}");
        const QString scrollStamp = LayoutId::makeScrollingId(tmplUuid);
        QCOMPARE(scrollStamp, QStringLiteral("scrolling:") + tmplUuid);
        QVERIFY(!LayoutId::isScrolling(scrollStamp));
        QVERIFY(LayoutId::isScrollingFamily(scrollStamp));
        QCOMPARE(LayoutId::extractTemplateId(scrollStamp), tmplUuid);
        QCOMPARE(LayoutId::extractTemplateIdView(scrollStamp), QStringView(tmplUuid));
        QCOMPARE(LayoutId::modeIdForLayoutId(scrollStamp), QString(ModeId::Scrolling));

        // Mismatch warnings stay intact (both owning and zero-allocation view forms)
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("non-autotile id")));
        QCOMPARE(LayoutId::extractAlgorithmId(scrollStamp), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("non-autotile id")));
        QVERIFY(LayoutId::extractAlgorithmIdView(scrollStamp).isEmpty());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("non-scrolling id")));
        QCOMPARE(LayoutId::extractTemplateId(autotileBsp), QString());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("non-scrolling id")));
        QVERIFY(LayoutId::extractTemplateIdView(autotileBsp).isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestLayoutId)
#include "test_layout_id.moc"
