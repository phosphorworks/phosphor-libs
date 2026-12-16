// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "TestClock.h"

#include <PhosphorAnimation/AnimatedValue.h>
#include <PhosphorAnimation/AnimationController.h>
#include <PhosphorAnimation/AnimationShaderEffect.h>
#include <PhosphorAnimation/AnimationShaderRegistry.h>
#include <PhosphorAnimation/Easing.h>
#include <PhosphorAnimation/PhosphorProfileRegistry.h>
#include <PhosphorAnimation/Profile.h>
#include <PhosphorAnimation/ProfilePaths.h>
#include <PhosphorAnimation/ProfileTree.h>
#include <PhosphorAnimation/ShaderProfile.h>
#include <PhosphorAnimation/ShaderProfileTree.h>
#include <PhosphorAnimation/Spring.h>
#include <PhosphorAnimation/SurfaceAnimator.h>

#include <PhosphorLayer/Role.h>
#include <PhosphorShellPatterns/Patterns.h>

#include <QColor>
#include <QRectF>
#include <QString>
#include <QTest>
#include <QVariantMap>

#include <array>
#include <memory>

using namespace PhosphorAnimation;
using namespace PhosphorAnimationShaders;
using namespace PhosphorAnimationLayer;
using PhosphorAnimation::Testing::TestClock;

namespace {

class BenchController final : public AnimationController<int>
{
public:
    mutable int repaintCount = 0;

protected:
    void onRepaintNeeded(int /*handle*/, const QRectF& /*bounds*/) const override
    {
        ++repaintCount;
    }
};

} // namespace

class TestPhosphorAnimationBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void controller_advanceAndRepaints_32_spring()
    {
        TestClock clock;
        BenchController controller;
        controller.setClock(&clock);
        controller.setCurve(std::make_shared<const Spring>(Spring::snappy()));

        for (int i = 0; i < 32; ++i) {
            const qreal y = static_cast<qreal>(i * 40);
            QVERIFY(
                controller.startAnimation(i + 1, QRectF(0.0, y, 400.0, 300.0), QRectF(500.0, y + 120.0, 600.0, 400.0)));
        }
        // Latch first tick so every benchmark iteration advances real dt.
        controller.advanceAnimations();

        const QRectF queryRegion(100.0, 100.0, 400.0, 400.0);
        int ticks = 0;
        QBENCHMARK {
            // Tiny dt keeps all 32 animations active across all iterations.
            clock.advanceMs(0.001);
            controller.advanceAnimations();
            controller.scheduleRepaints();
            if (controller.hasAnimationsIntersecting(queryRegion)) {
                ++ticks;
            }
        }
        QVERIFY(ticks > 0);
        QVERIFY(controller.repaintCount > 0);
    }

    void controller_startTickReap_32()
    {
        TestClock clock;
        BenchController controller;
        controller.setClock(&clock);
        controller.setCurve(std::make_shared<const Spring>(Spring::snappy()));

        // Warm up steady-state storage before measuring.
        for (int i = 0; i < 32; ++i) {
            controller.startAnimation(i + 1, QRectF(0.0, 0.0, 300.0, 200.0), QRectF(400.0, 200.0, 500.0, 350.0));
        }
        controller.reapAllAnimations();

        int reapedTotal = 0;
        QBENCHMARK {
            for (int i = 0; i < 32; ++i) {
                const qreal y = static_cast<qreal>(i * 30);
                controller.startAnimation(i + 1, QRectF(0.0, y, 300.0, 200.0), QRectF(450.0, y + 100.0, 500.0, 350.0));
            }
            for (int t = 0; t < 4; ++t) {
                clock.advanceMs(16.0);
                controller.advanceAnimations();
                controller.scheduleRepaints();
            }
            reapedTotal += controller.reapAllAnimations();
        }
        QVERIFY(reapedTotal > 0);
    }

    void animatedValue_bounds_64_spring()
    {
        TestClock clock;
        MotionSpec<QRectF> spec;
        spec.clock = &clock;
        spec.profile.curve = std::make_shared<const Spring>(Spring::bouncy());

        AnimatedValue<QRectF> anim;
        QVERIFY(anim.start(QRectF(10.0, 20.0, 400.0, 300.0), QRectF(610.0, 320.0, 800.0, 600.0), spec));

        qreal areaSum = 0.0;
        QBENCHMARK {
            qreal acc = 0.0;
            for (int i = 0; i < 64; ++i) {
                const QRectF b = anim.bounds();
                acc += b.width() + b.height();
            }
            areaSum = acc;
        }
        QVERIFY(areaSum > 0.0);
    }

    void profileTree_resolve_64()
    {
        ProfileTree tree;
        Profile base;
        base.duration = 180.0;
        base.curve = std::make_shared<const Easing>();
        tree.setBaseline(base);

        Profile win;
        win.duration = 200.0;
        tree.setOverride(ProfilePaths::Window, win);

        Profile open;
        open.minDistance = 8;
        tree.setOverride(ProfilePaths::WindowOpen, open);

        Profile popup;
        popup.duration = 140.0;
        tree.setOverride(ProfilePaths::Popup, popup);

        const std::array<QString, 4> paths = {
            ProfilePaths::WindowOpen,
            ProfilePaths::WindowPlaceIn,
            ProfilePaths::PopupLayoutPickerShow,
            ProfilePaths::WidgetPulseFast,
        };

        qreal durationSum = 0.0;
        QBENCHMARK {
            qreal acc = 0.0;
            for (int r = 0; r < 16; ++r) {
                for (const QString& p : paths) {
                    acc += tree.resolve(p).effectiveDuration();
                }
            }
            durationSum = acc;
        }
        QVERIFY(durationSum > 0.0);
    }

    void shaderProfileTree_resolveWithDefault_64()
    {
        ShaderProfileTree tree;
        ShaderProfile base;
        base.effectId = QStringLiteral("fade");
        tree.setBaseline(base);

        ShaderProfile winMove;
        winMove.effectId = QStringLiteral("wobble");
        tree.setOverride(ProfilePaths::WindowMove, winMove);

        ShaderProfile shell;
        shell.effectId = QStringLiteral("popin");
        tree.setOverride(ProfilePaths::Shell, shell);

        ShaderProfile placeIn;
        placeIn.effectId = QString();
        tree.setOverride(ProfilePaths::WindowPlaceIn, placeIn);

        const std::array<QString, 4> paths = {
            ProfilePaths::WindowOpen,
            ProfilePaths::WindowMove,
            ProfilePaths::ShellAppletPopupShow,
            ProfilePaths::WindowPlaceIn,
        };

        qsizetype idLenSum = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int r = 0; r < 16; ++r) {
                for (const QString& p : paths) {
                    acc += resolveShaderWithDefault(tree, p).effectiveEffectId().size();
                }
            }
            idLenSum = acc;
        }
        QVERIFY(idLenSum > 0);
    }

    void profileRegistry_resolveWithInheritance_64()
    {
        PhosphorProfileRegistry registry;
        registry.setLowPrecedenceOwnerTag(QStringLiteral("seeds"));

        Profile seed;
        seed.duration = 160.0;
        seed.curve = std::make_shared<const Easing>();
        registry.registerProfile(ProfilePaths::Window, seed, QStringLiteral("seeds"));
        registry.registerProfile(ProfilePaths::Popup, seed, QStringLiteral("seeds"));

        Profile user;
        user.duration = 240.0;
        registry.registerProfile(ProfilePaths::WindowAppearance, user);

        const std::array<QString, 4> paths = {
            ProfilePaths::WindowOpen,
            ProfilePaths::WindowPlaceIn,
            ProfilePaths::PopupLayoutPickerShow,
            ProfilePaths::WidgetPulseFast,
        };

        qreal durationSum = 0.0;
        QBENCHMARK {
            qreal acc = 0.0;
            for (int r = 0; r < 16; ++r) {
                for (const QString& p : paths) {
                    acc += registry.resolveWithInheritance(p).effectiveDuration();
                }
            }
            durationSum = acc;
        }
        QVERIFY(durationSum > 0.0);
    }

    void curve_tryParse_64()
    {
        const std::array<QString, 4> easingSpecs = {
            QStringLiteral("0.33, 1.00, 0.68, 1.00"),
            QStringLiteral("elastic-out:1.25,0.35"),
            QStringLiteral("bounce-in-out:1.50,4"),
            QStringLiteral("0.22,1.0,0.36,1.0"),
        };
        const std::array<QString, 2> springSpecs = {
            QStringLiteral("spring:12.0,0.8"),
            QStringLiteral("16.5, 0.95"),
        };

        int parsedCount = 0;
        QBENCHMARK {
            int acc = 0;
            for (int r = 0; r < 16; ++r) {
                for (const QString& s : easingSpecs) {
                    if (Easing::tryParse(s).has_value()) {
                        ++acc;
                    }
                }
                for (const QString& s : springSpecs) {
                    if (Spring::tryParse(s).has_value()) {
                        ++acc;
                    }
                }
            }
            parsedCount = acc;
        }
        QCOMPARE(parsedCount, 96);
    }

    void shaderRegistry_translateParams_64()
    {
        AnimationShaderEffect eff;
        eff.id = QStringLiteral("bench-effect");
        eff.fragmentShaderPath = QStringLiteral("/tmp/effect.frag");
        eff.sourceDir = QStringLiteral("/tmp");
        for (int i = 0; i < 6; ++i) {
            AnimationShaderEffect::ParameterInfo p;
            p.id = QStringLiteral("param%1").arg(i);
            p.type = (i == 0) ? QStringLiteral("color") : (i == 1 ? QStringLiteral("bool") : QStringLiteral("float"));
            p.defaultValue = (i == 0) ? QVariant(QColor(255, 128, 0)) : QVariant(0.5);
            eff.parameters.append(p);
        }

        QVariantMap friendly;
        friendly.insert(QStringLiteral("param0"), QColor(10, 20, 30));
        friendly.insert(QStringLiteral("param1"), true);
        friendly.insert(QStringLiteral("param2"), 0.75);

        qsizetype sizeSum = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int i = 0; i < 64; ++i) {
                acc += AnimationShaderRegistry::translateAnimationParams(eff, friendly).size();
            }
            sizeSum = acc;
        }
        QCOMPARE(sizeSum, 64 * 6);
    }

    void surfaceAnimator_configForRole_64()
    {
        PhosphorProfileRegistry registry;
        SurfaceAnimator animator(registry);
        const std::array<QString, 6> prefixes = {
            QStringLiteral("phosphor-layout-osd"),  QStringLiteral("phosphor-layout-picker"),
            QStringLiteral("phosphor-snap-assist"), QStringLiteral("phosphor-zone-selector"),
            QStringLiteral("phosphor-cheatsheet"),  QStringLiteral("phosphor-layout-osd-locked"),
        };
        for (const QString& prefix : prefixes) {
            SurfaceAnimator::Config cfg;
            cfg.showProfile = QStringLiteral("popup.show");
            cfg.hideProfile = QStringLiteral("popup.hide");
            animator.registerConfigForRole(PhosphorShellPatterns::Modal().withScopePrefix(prefix), cfg);
        }
        const std::array<PhosphorLayer::Role, 4> queries = {
            PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("phosphor-layout-osd-DP1-1")),
            PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("phosphor-layout-picker-DP1-2")),
            PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("phosphor-layout-osd-locked-DP1-3")),
            PhosphorShellPatterns::Modal().withScopePrefix(QStringLiteral("phosphor-unknown-DP1-4")),
        };

        qsizetype lenSum = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int r = 0; r < 16; ++r) {
                for (const auto& role : queries) {
                    acc += animator.configForRole(role).showProfile.size();
                }
            }
            lenSum = acc;
        }
        QVERIFY(lenSum > 0);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorAnimationBenchmark)
#include "test_animation_benchmark.moc"
