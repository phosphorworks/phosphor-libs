// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorRules/WindowQuery.h>

#include <QSet>
#include <QTest>

#include <vector>

using namespace PhosphorRules;
using PhosphorProtocol::WindowType;

class TestWindowQuery : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    void testContextOnlyQuery_hasNoWindow()
    {
        WindowQuery q;
        q.screenId = QStringLiteral("DP-2");
        q.virtualDesktop = 2;
        q.activity = QStringLiteral("{work}");
        QVERIFY(!q.hasWindow());
    }

    void testPerWindowQuery_hasWindow()
    {
        WindowQuery q;
        q.appId = QStringLiteral("org.kde.konsole");
        QVERIFY(q.hasWindow());
    }

    void testValueForField_contextAlwaysPresent()
    {
        WindowQuery q;
        q.screenId = QStringLiteral("DP-1");
        q.virtualDesktop = 3;
        q.activity = QStringLiteral("{act}");
        q.screenOrientation = QStringLiteral("portrait");
        q.colorScheme = QStringLiteral("dark");

        QCOMPARE(q.valueForField(Field::ScreenId)->toString(), QStringLiteral("DP-1"));
        QCOMPARE(q.valueForField(Field::VirtualDesktop)->toInt(), 3);
        QCOMPARE(q.valueForField(Field::Activity)->toString(), QStringLiteral("{act}"));
        // Context fields, always present — empty when unpopulated by a resolver.
        QCOMPARE(q.valueForField(Field::ScreenOrientation)->toString(), QStringLiteral("portrait"));
        QCOMPARE(q.valueForField(Field::ColorScheme)->toString(), QStringLiteral("dark"));
        // A windowless query carrying only context fields is still not a window.
        QVERIFY(!q.hasWindow());
    }

    void testValueForField_absentWindowAttribute()
    {
        WindowQuery q; // no window attributes
        QVERIFY(!q.valueForField(Field::AppId).has_value());
        QVERIFY(!q.valueForField(Field::Title).has_value());
        QVERIFY(!q.valueForField(Field::Pid).has_value());
        QVERIFY(!q.valueForField(Field::WindowType).has_value());
        QVERIFY(!q.valueForField(Field::IsSticky).has_value());
        QVERIFY(!q.valueForField(Field::IsFocused).has_value());
    }

    void testValueForField_presentWindowAttribute()
    {
        WindowQuery q;
        q.appId = QStringLiteral("firefox");
        q.pid = 4242;
        q.windowType = WindowType::Dialog;
        q.isFullscreen = true;
        q.isFocused = true;

        QCOMPARE(q.valueForField(Field::AppId)->toString(), QStringLiteral("firefox"));
        QCOMPARE(q.valueForField(Field::Pid)->toInt(), 4242);
        // WindowType resolves to its underlying int.
        QCOMPARE(q.valueForField(Field::WindowType)->toInt(), static_cast<int>(WindowType::Dialog));
        QCOMPARE(q.valueForField(Field::IsFullscreen)->toBool(), true);
        QCOMPARE(q.valueForField(Field::IsFocused)->toBool(), true);
    }

    void testValueForField_falseBoolIsStillPresent()
    {
        WindowQuery q;
        q.isMinimized = false;
        const auto v = q.valueForField(Field::IsMinimized);
        QVERIFY(v.has_value()); // present even though false
        QCOMPARE(v->toBool(), false);
    }

    void testValueForField_newTransientNotificationSizeFields()
    {
        WindowQuery q;
        // Absent by default — inert during windowless context resolution.
        QVERIFY(!q.valueForField(Field::IsTransient).has_value());
        QVERIFY(!q.valueForField(Field::IsNotification).has_value());
        QVERIFY(!q.valueForField(Field::Width).has_value());
        QVERIFY(!q.valueForField(Field::Height).has_value());

        q.isTransient = true;
        q.isNotification = false;
        q.width = 320;
        q.height = 240;
        QCOMPARE(q.valueForField(Field::IsTransient)->toBool(), true);
        // Present even though false (mirrors the bool-field contract above).
        QVERIFY(q.valueForField(Field::IsNotification).has_value());
        QCOMPARE(q.valueForField(Field::IsNotification)->toBool(), false);
        QCOMPARE(q.valueForField(Field::Width)->toInt(), 320);
        QCOMPARE(q.valueForField(Field::Height)->toInt(), 240);
        QVERIFY(q.hasWindow());
    }

    void testValueForField_kwinPropertyFields()
    {
        WindowQuery q;
        // Absent by default — inert during windowless context resolution.
        QVERIFY(!q.valueForField(Field::KeepAbove).has_value());
        QVERIFY(!q.valueForField(Field::KeepBelow).has_value());
        QVERIFY(!q.valueForField(Field::SkipTaskbar).has_value());
        QVERIFY(!q.valueForField(Field::SkipPager).has_value());
        QVERIFY(!q.valueForField(Field::SkipSwitcher).has_value());
        QVERIFY(!q.valueForField(Field::IsModal).has_value());
        QVERIFY(!q.valueForField(Field::HasDecoration).has_value());
        QVERIFY(!q.valueForField(Field::IsResizable).has_value());
        QVERIFY(!q.valueForField(Field::IsMovable).has_value());
        QVERIFY(!q.valueForField(Field::IsMaximizable).has_value());
        QVERIFY(!q.valueForField(Field::PositionX).has_value());
        QVERIFY(!q.valueForField(Field::PositionY).has_value());
        QVERIFY(!q.valueForField(Field::CaptionNormal).has_value());
        QVERIFY(!q.valueForField(Field::WindowTag).has_value());
        QVERIFY(!q.hasWindow());

        q.keepAbove = true;
        q.keepBelow = false;
        q.skipTaskbar = true;
        q.skipPager = false;
        q.skipSwitcher = true;
        q.isModal = false;
        q.hasDecoration = true;
        q.isResizable = false;
        q.isMovable = true;
        q.isMaximizable = false;
        q.positionX = -50; // a negative X is valid (window straddling the left edge)
        q.positionY = 100;
        q.captionNormal = QStringLiteral("Firefox");
        q.windowTag = QString(); // an app that gives no tag: present, and empty

        QCOMPARE(q.valueForField(Field::KeepAbove)->toBool(), true);
        // Present even though false (the bool-field contract).
        QVERIFY(q.valueForField(Field::KeepBelow).has_value());
        QCOMPARE(q.valueForField(Field::KeepBelow)->toBool(), false);
        QCOMPARE(q.valueForField(Field::SkipTaskbar)->toBool(), true);
        QCOMPARE(q.valueForField(Field::SkipPager)->toBool(), false);
        QCOMPARE(q.valueForField(Field::SkipSwitcher)->toBool(), true);
        QCOMPARE(q.valueForField(Field::IsModal)->toBool(), false);
        QCOMPARE(q.valueForField(Field::HasDecoration)->toBool(), true);
        QCOMPARE(q.valueForField(Field::IsResizable)->toBool(), false);
        QCOMPARE(q.valueForField(Field::IsMovable)->toBool(), true);
        // Present even though false (the bool-field contract).
        QVERIFY(q.valueForField(Field::IsMaximizable).has_value());
        QCOMPARE(q.valueForField(Field::IsMaximizable)->toBool(), false);
        QCOMPARE(q.valueForField(Field::PositionX)->toInt(), -50);
        QCOMPARE(q.valueForField(Field::PositionY)->toInt(), 100);
        QCOMPARE(q.valueForField(Field::CaptionNormal)->toString(), QStringLiteral("Firefox"));
        QVERIFY(q.valueForField(Field::WindowTag).has_value());
        QVERIFY(q.valueForField(Field::WindowTag)->toString().isEmpty());
        q.windowTag = QStringLiteral("region-editor");
        QCOMPARE(q.valueForField(Field::WindowTag)->toString(), QStringLiteral("region-editor"));
        QVERIFY(q.hasWindow());
    }

    void testValueForField_eachFieldReadsItsOwnMember()
    {
        // Two bool fields with the same value hide a swap. Each case sets one
        // member and reads every field: only the field of that member changes.
        struct Case
        {
            Field field;
            WindowQuery query;
            QVariant expected;
        };
        const auto with = [](auto member, const auto& value) {
            WindowQuery q;
            q.*member = value;
            return q;
        };
        const QString text = QStringLiteral("text");
        const std::vector<Case> cases = {
            {Field::AppId, with(&WindowQuery::appId, text), text},
            {Field::WindowClass, with(&WindowQuery::windowClass, text), text},
            {Field::DesktopFile, with(&WindowQuery::desktopFile, text), text},
            {Field::WindowRole, with(&WindowQuery::windowRole, text), text},
            {Field::Title, with(&WindowQuery::title, text), text},
            {Field::Pid, with(&WindowQuery::pid, 7), 7},
            {Field::WindowType, with(&WindowQuery::windowType, WindowType::Dialog),
             static_cast<int>(WindowType::Dialog)},
            {Field::IsSticky, with(&WindowQuery::isSticky, true), true},
            {Field::IsFullscreen, with(&WindowQuery::isFullscreen, true), true},
            {Field::IsMinimized, with(&WindowQuery::isMinimized, true), true},
            {Field::ScreenId, with(&WindowQuery::screenId, text), text},
            {Field::VirtualDesktop, with(&WindowQuery::virtualDesktop, 7), 7},
            {Field::Activity, with(&WindowQuery::activity, text), text},
            {Field::ScreenOrientation, with(&WindowQuery::screenOrientation, text), text},
            {Field::ColorScheme, with(&WindowQuery::colorScheme, text), text},
            {Field::ScreenWidth, with(&WindowQuery::screenWidth, 7), 7},
            {Field::ScreenHeight, with(&WindowQuery::screenHeight, 7), 7},
            {Field::ScreenAspectRatio, with(&WindowQuery::screenAspectRatio, text), text},
            {Field::IsMaximized, with(&WindowQuery::isMaximized, true), true},
            {Field::IsFocused, with(&WindowQuery::isFocused, true), true},
            {Field::IsTransient, with(&WindowQuery::isTransient, true), true},
            {Field::IsNotification, with(&WindowQuery::isNotification, true), true},
            {Field::Width, with(&WindowQuery::width, 7), 7},
            {Field::Height, with(&WindowQuery::height, 7), 7},
            {Field::KeepAbove, with(&WindowQuery::keepAbove, true), true},
            {Field::KeepBelow, with(&WindowQuery::keepBelow, true), true},
            {Field::SkipTaskbar, with(&WindowQuery::skipTaskbar, true), true},
            {Field::SkipPager, with(&WindowQuery::skipPager, true), true},
            {Field::SkipSwitcher, with(&WindowQuery::skipSwitcher, true), true},
            {Field::IsModal, with(&WindowQuery::isModal, true), true},
            {Field::HasDecoration, with(&WindowQuery::hasDecoration, true), true},
            {Field::IsResizable, with(&WindowQuery::isResizable, true), true},
            {Field::IsMovable, with(&WindowQuery::isMovable, true), true},
            {Field::IsMaximizable, with(&WindowQuery::isMaximizable, true), true},
            {Field::PositionX, with(&WindowQuery::positionX, 7), 7},
            {Field::PositionY, with(&WindowQuery::positionY, 7), 7},
            {Field::CaptionNormal, with(&WindowQuery::captionNormal, text), text},
            {Field::WindowTag, with(&WindowQuery::windowTag, text), text},
        };

        const WindowQuery empty;
        QSet<Field> covered;
        for (const Case& c : cases) {
            covered.insert(c.field);
            for (const Case& other : cases) {
                const std::optional<QVariant> value = c.query.valueForField(other.field);
                const QByteArray where =
                    fieldToString(c.field).toUtf8() + " set, " + fieldToString(other.field).toUtf8() + " read";
                if (other.field != c.field) {
                    QVERIFY2(value == empty.valueForField(other.field), where.constData());
                    continue;
                }
                QVERIFY2(value.has_value(), where.constData());
                // QVariant compares a bool with an int by value, so the type needs its own check.
                QCOMPARE(value->typeId(), c.expected.typeId());
                QCOMPARE(*value, c.expected);
            }
        }
        // A new built-in field needs a case here.
        QCOMPARE(covered.size(), qsizetype(BuiltinFieldCount));
    }

    void testValueForField_screenShapeFields()
    {
        // The screen width and height are optional because no width means
        // "unknown", while the aspect ratio is a
        // present string that is empty when unknown. All three are context
        // fields, so none of their states makes the query look per-window.
        WindowQuery q;
        QVERIFY(!q.valueForField(Field::ScreenWidth).has_value());
        QVERIFY(!q.valueForField(Field::ScreenHeight).has_value());
        // Engaged-empty, NOT absent: a positive leaf is false against it and a
        // negated one matches, which is why the context resolvers refuse a
        // negated aspect leaf while the size is unknown.
        QVERIFY(q.valueForField(Field::ScreenAspectRatio).has_value());
        QVERIFY(q.valueForField(Field::ScreenAspectRatio)->toString().isEmpty());
        QVERIFY(!q.hasWindow());
        for (const Field field : {Field::ScreenWidth, Field::ScreenHeight, Field::ScreenAspectRatio}) {
            QVERIFY(!windowSourcedFields().contains(field));
        }

        q.screenWidth = 5120;
        q.screenHeight = 1440;
        q.screenAspectRatio = QStringLiteral("32:9");
        QCOMPARE(q.valueForField(Field::ScreenWidth)->toInt(), 5120);
        QCOMPARE(q.valueForField(Field::ScreenHeight)->toInt(), 1440);
        QCOMPARE(q.valueForField(Field::ScreenAspectRatio)->toString(), QStringLiteral("32:9"));
        QVERIFY(!q.hasWindow());

        // Each dimension stands alone: engaging the width does not engage the
        // height.
        WindowQuery widthOnly;
        widthOnly.screenWidth = 2560;
        QCOMPARE(widthOnly.valueForField(Field::ScreenWidth)->toInt(), 2560);
        QVERIFY(!widthOnly.valueForField(Field::ScreenHeight).has_value());
    }
};

QTEST_GUILESS_MAIN(TestWindowQuery)
#include "test_windowquery.moc"
