// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAnimation/AnimatedValue.h>
#include <PhosphorAnimation/Easing.h>
#include <PhosphorAnimation/Profile.h>
#include <PhosphorAnimation/Spring.h>
#include <PhosphorAnimation/PhosphorCurve.h>
#include <PhosphorAnimation/PhosphorMotionResolver.h>
#include <PhosphorAnimation/PhosphorProfile.h>
#include <PhosphorAnimation/PhosphorProfileRegistry.h>

#include <QEasingCurve>
#include <QSignalSpy>
#include <QTest>
#include <QVariant>

#include <QtMath>

using namespace PhosphorAnimation;

class TestPhosphorMotionResolver : public QObject
{
    Q_OBJECT

private:
    /// Per-test registry. PhosphorMotionResolver reads through
    /// `PhosphorProfileRegistry::defaultRegistry()` — we publish this
    /// instance in init() and clear in cleanup() so the global handle
    /// is symmetric across tests. Phase A3 of the architecture refactor
    /// retired the `PhosphorProfileRegistry::instance()` Meyers
    /// singleton.
    PhosphorProfileRegistry m_registry;

private Q_SLOTS:
    void init()
    {
        m_registry.clear();
        PhosphorProfileRegistry::setDefaultRegistry(&m_registry);
    }

    void cleanup()
    {
        PhosphorProfileRegistry::setDefaultRegistry(nullptr);
        m_registry.clear();
    }

    // ─── Profile dispatch (decision R) ───

    /// Default-constructed: resolvedProfile defaults, duration is
    /// Profile::DefaultDuration rounded to int ms (150).
    void testDefaults()
    {
        PhosphorMotionResolver a;
        QCOMPARE(a.duration(), qRound(Profile::DefaultDuration));
        QVERIFY(!a.resolvedProfile().duration.has_value()); // No explicit duration set
    }

    /// PhosphorProfile value branch — snapshot installs verbatim,
    /// no registry indirection.
    void testProfileValueSnapshot()
    {
        PhosphorMotionResolver a;
        PhosphorProfile p;
        p.setDuration(300.0);

        QSignalSpy spy(&a, &PhosphorMotionResolver::profileChanged);
        a.setProfile(QVariant::fromValue(p));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(a.duration(), 300);
    }

    /// Path-string branch — resolves through the registry.
    void testProfilePathBranchResolvesViaRegistry()
    {
        Profile registered;
        registered.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("x"), registered);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("x"));
        QCOMPARE(a.duration(), 400);
    }

    /// Path-string for a missing path — resolves to defaults, but
    /// live-rebinds when the path is later registered.
    ///
    /// The registry signal uses `Qt::QueuedConnection` so the re-resolve
    /// runs on the receiver's event loop, so QML reads the new duration
    /// and easing on its own thread after an off-thread registerProfile. Tests must spin the event loop after mutating
    /// the registry to observe the effect — `QTRY_COMPARE` pumps events
    /// and polls until the condition holds or the timeout expires.
    void testProfilePathLiveRebinds()
    {
        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("later"));
        QCOMPARE(a.duration(), qRound(Profile::DefaultDuration));

        Profile p;
        p.duration = 200.0;
        m_registry.registerProfile(QStringLiteral("later"), p);
        QTRY_COMPARE(a.duration(), 200);
    }

    // ─── durationOverride (B3: theme-scaling escape hatch) ───

    void testDurationOverrideWinsOverProfile()
    {
        PhosphorMotionResolver a;
        Profile registered;
        registered.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("p"), registered);
        a.setProfile(QStringLiteral("p"));
        QCOMPARE(a.duration(), 400);

        a.setDurationOverride(200);
        QCOMPARE(a.duration(), 200);
    }

    void testDurationOverrideZeroMeansNoAnimation()
    {
        PhosphorMotionResolver a;
        Profile registered;
        registered.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("p"), registered);
        a.setProfile(QStringLiteral("p"));
        a.setDurationOverride(200);
        QCOMPARE(a.duration(), 200);

        // Zero is a real override meaning "no animation", not "unset". This is
        // what a bound Kirigami.Units.shortDuration evaluates to once the user
        // sets Plasma's animation speed to zero, so it has to reach the
        // animation as 0. Falling back to the profile here would play the
        // animation at its full 400 ms precisely when the user asked for none.
        a.setDurationOverride(0);
        QCOMPARE(a.duration(), 0);
    }

    void testDurationOverrideNegativeTreatedAsUnset()
    {
        PhosphorMotionResolver a;
        Profile registered;
        registered.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("p"), registered);
        a.setProfile(QStringLiteral("p"));

        a.setDurationOverride(-50); // below the -1 sentinel — treat as "no override"
        QCOMPARE(a.duration(), 400);
    }

    void testDurationOverrideDefaultsToUnset()
    {
        PhosphorMotionResolver a;
        Profile registered;
        registered.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("p"), registered);

        // The default must be the -1 sentinel, not 0: a 0 default would make
        // every animation that never sets an override instant.
        QCOMPARE(a.durationOverride(), -1);
        a.setProfile(QStringLiteral("p"));
        QCOMPARE(a.duration(), 400);
    }

    void testDurationOverrideEmitsSignal()
    {
        PhosphorMotionResolver a;
        QSignalSpy spy(&a, &PhosphorMotionResolver::durationOverrideChanged);
        a.setDurationOverride(250);
        QCOMPARE(spy.count(), 1);
        a.setDurationOverride(250); // same value — no signal
        QCOMPARE(spy.count(), 1);
        a.setDurationOverride(300); // change → signal
        QCOMPARE(spy.count(), 2);
    }

    void testDurationOverrideSurvivesProfileRebind()
    {
        // User sets the override, then rebinds the profile (live reload
        // fires profileChanged, or QML author swaps path at runtime).
        // The override is a caller-property, not a profile-property —
        // it must persist across rebinds.
        PhosphorMotionResolver a;
        a.setDurationOverride(250);

        Profile p1;
        p1.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("a"), p1);
        a.setProfile(QStringLiteral("a"));
        QCOMPARE(a.duration(), 250); // override still wins

        Profile p2;
        p2.duration = 600.0;
        m_registry.registerProfile(QStringLiteral("b"), p2);
        a.setProfile(QStringLiteral("b"));
        QCOMPARE(a.duration(), 250); // override still wins after rebind
    }

    /// profilesReloaded bulk-signal triggers re-resolve of the bound
    /// path. Same queued-connection caveat as
    /// `testProfilePathLiveRebinds` — needs QTRY_COMPARE to spin the
    /// event loop.
    void testProfileReloadRebinds()
    {
        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("bulk"));

        QHash<QString, Profile> all;
        Profile p;
        p.duration = 600.0;
        all.insert(QStringLiteral("bulk"), p);
        m_registry.reloadAll(all);

        QTRY_COMPARE(a.duration(), 600);
    }

    /// Switching from a path binding to a value snapshot disconnects
    /// the registry signal — subsequent registry writes to the OLD
    /// path must not affect the animation.
    void testSwitchFromPathToValueDisconnects()
    {
        Profile initial;
        initial.duration = 100.0;
        m_registry.registerProfile(QStringLiteral("old"), initial);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("old"));
        QCOMPARE(a.duration(), 100);

        PhosphorProfile snapshot;
        snapshot.setDuration(500.0);
        a.setProfile(QVariant::fromValue(snapshot));
        QCOMPARE(a.duration(), 500);

        // Updating the old registered path must not affect us now.
        Profile updated;
        updated.duration = 999.0;
        m_registry.registerProfile(QStringLiteral("old"), updated);
        QCOMPARE(a.duration(), 500); // still the snapshot's value
    }

    /// Garbage QVariant input falls through to defaults rather than
    /// crashing.
    void testGarbageProfileFallsBackToDefault()
    {
        PhosphorMotionResolver a;
        a.setProfile(QVariant::fromValue(42)); // int — unrecognized
        QCOMPARE(a.duration(), qRound(Profile::DefaultDuration));
    }

    // ─── Easing curve verification ───
    //
    // Note: we cannot construct a standalone QEasingCurve::BezierSpline
    // and call valueForProgress() in this test binary. Qt 6.10 on
    // aarch64 / GCC 15 has a heap-corruption bug in the standalone
    // QEasingCurve BezierSpline evaluator (QTBUG-132321). The
    // production path (the easing of a PropertyAnimation inside a
    // QML scene) is unaffected because the Qt Quick animation job
    // evaluates the spline through its own QAnimationJobUtils code
    // path. We test the sampling geometry and boundary conditions
    // here; full curve-accuracy testing lives in pa_test_easing
    // which exercises Curve::evaluate() directly without QEasingCurve.

    /// The default fallback curve (OutCubic) must be monotonically
    /// increasing and satisfy f(0)=0, f(1)=1. The BezierSpline
    /// approximation in `easingFor` samples at 1/3 and 2/3
    /// within each of `PhosphorMotionResolver::kBezierSplineSegments`
    /// segments — verify those sample points are monotonic and
    /// within [0,1].
    void testBezierSplineSamplingGeometry()
    {
        const auto curve = defaultFallbackCurve();

        // Boundary conditions.
        QCOMPARE(curve->evaluate(0.0), 0.0);
        QCOMPARE(curve->evaluate(1.0), 1.0);

        // Replicate easingFor()'s sampling to verify
        // the control-point geometry is valid for a monotonic curve.
        // Uses the same public constant the production code uses so
        // a future retune of the segment count exercises this test
        // without a manual touch.
        constexpr int kSegments = PhosphorMotionResolver::kBezierSplineSegments;
        qreal prevY = 0.0;

        for (int i = 0; i < kSegments; ++i) {
            const qreal t0 = static_cast<qreal>(i) / kSegments;
            const qreal t1 = static_cast<qreal>(i + 1) / kSegments;
            const qreal tMid1 = t0 + (t1 - t0) / 3.0;
            const qreal tMid2 = t0 + 2.0 * (t1 - t0) / 3.0;

            const qreal y1 = curve->evaluate(tMid1);
            const qreal y2 = curve->evaluate(tMid2);
            const qreal yEnd = curve->evaluate(t1);

            // All sampled Y values must be in [0, 1].
            QVERIFY2(y1 >= 0.0 && y1 <= 1.0,
                     qPrintable(QStringLiteral("c1 y=%1 out of range at segment %2").arg(y1, 0, 'f', 6).arg(i)));
            QVERIFY2(y2 >= 0.0 && y2 <= 1.0,
                     qPrintable(QStringLiteral("c2 y=%1 out of range at segment %2").arg(y2, 0, 'f', 6).arg(i)));
            QVERIFY2(yEnd >= 0.0 && yEnd <= 1.0,
                     qPrintable(QStringLiteral("end y=%1 out of range at segment %2").arg(yEnd, 0, 'f', 6).arg(i)));

            // OutCubic is monotonically increasing — each segment
            // end must be >= the previous segment end.
            QVERIFY2(yEnd >= prevY - 1e-12,
                     qPrintable(QStringLiteral("monotonicity violated: segment %1 end=%2 < prev=%3")
                                    .arg(i)
                                    .arg(yEnd, 0, 'f', 6)
                                    .arg(prevY, 0, 'f', 6)));
            prevY = yEnd;
        }

        // Final segment end must be 1.0.
        QCOMPARE(prevY, 1.0);
    }

    /// Regression guard for the Qt 6.11 `QEasingCurve::BezierSpline` /
    /// `QQuickPropertyAnimation::setEasing` heap-corruption bug (see
    /// commit `1f09962d`). The production code caps the sampling at
    /// `kBezierSplineSegments`; this test installs a spring profile
    /// (which takes the parametric-sampling branch, not the
    /// cubic-bezier fast path) and asserts the resulting easing's
    /// cubic-spline representation stays well below Qt's boundary.
    ///
    /// A regression here would re-open the heap-corruption window — any
    /// change that raises `kBezierSplineSegments` to 11 or more must
    /// also adjust Qt, not just this cap. The production `static_assert`
    /// in phosphormotionresolver.cpp is the belt; this test is the
    /// suspenders, covering the runtime install path the assert can't.
    void testParametricCurveStaysUnderQtSegmentBoundary()
    {
        // Build a spring profile. Spring curves dispatch to the
        // parametric-sampling branch (they are NOT the CubicBezier
        // fast-path shape).
        Profile p;
        p.curve = std::make_shared<Spring>(12.0, 0.6);
        p.duration = 250.0;
        m_registry.registerProfile(QStringLiteral("test.spring"), p);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("test.spring"));

        // The installed QEasingCurve's cubic-spline serialization
        // encodes each segment as three QPointFs (c1, c2, end), so
        // `size() / 3` is the segment count. Must stay strictly under
        // Qt's 11-segment heap-corruption boundary.
        const QVector<QPointF> spline = a.easing().toCubicSpline();
        const int segmentCount = static_cast<int>(spline.size() / 3);
        QCOMPARE(segmentCount, PhosphorMotionResolver::kBezierSplineSegments);
        QVERIFY2(segmentCount < 11,
                 qPrintable(QStringLiteral("installed easing has %1 segments — at or above Qt 6.11's "
                                           "setEasing heap-corruption boundary (11)")
                                .arg(segmentCount)));
    }

    /// Companion to `testParametricCurveStaysUnderQtSegmentBoundary` —
    /// exercises the elastic sampling path (a DIFFERENT parametric curve
    /// family from Spring) so we catch a future change that accidentally
    /// routes one family through the fast path while leaving the other
    /// on the sampling path with >= 11 segments.
    ///
    /// Also re-asserts the `static_assert(kSegments < 11, …)` compile-time
    /// guard is in place by checking the exposed constant — if someone
    /// were to raise `kBezierSplineSegments` to 11 the build would break
    /// first on the static_assert, and THIS test breaks on the constant.
    void testBezierSplineCappedAtSafeSegmentCount()
    {
        // Compile-time constant must be under the Qt boundary. Paired with the
        // `static_assert(kSegments < 11, ...)` in phosphormotionresolver.cpp.
        static_assert(PhosphorMotionResolver::kBezierSplineSegments < 11,
                      "kBezierSplineSegments exceeds Qt's setEasing heap-corruption boundary");

        // ElasticOut takes the parametric sampling branch — NOT the
        // cubic-bezier fast path. Distinct from Spring to catch family-
        // specific regressions.
        Profile p;
        p.curve = std::make_shared<Easing>(Easing::fromString(QStringLiteral("elastic-out:1.0,0.3")));
        p.duration = 300.0;
        m_registry.registerProfile(QStringLiteral("test.elastic"), p);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("test.elastic"));

        const QVector<QPointF> spline = a.easing().toCubicSpline();
        const int segmentCount = static_cast<int>(spline.size() / 3);
        QCOMPARE(segmentCount, PhosphorMotionResolver::kBezierSplineSegments);
        QVERIFY2(segmentCount < 11,
                 qPrintable(QStringLiteral("installed easing has %1 segments — at or above Qt 6.11's "
                                           "setEasing heap-corruption boundary (11)")
                                .arg(segmentCount)));
    }

    /// Default-constructed animation installs the library-default
    /// curve (OutCubic). Verify the resolved profile reflects this.
    void testDefaultResolvedProfileHasNoCurve()
    {
        PhosphorMotionResolver a;
        // The resolved profile is default-constructed — no explicit
        // curve, so easingFor() uses defaultFallbackCurve().
        QVERIFY(!a.resolvedProfile().curve);
    }

    /// Setting a profile with a custom duration updates both the
    /// duration and the resolved profile accordingly.
    void testProfileCurveUpdatesResolvedProfile()
    {
        PhosphorMotionResolver a;

        PhosphorProfile p;
        p.setDuration(500.0);
        a.setProfile(QVariant::fromValue(p));

        // Duration must have changed.
        QCOMPARE(a.duration(), 500);
        // Resolved profile must carry the new duration.
        QVERIFY(a.resolvedProfile().duration.has_value());
        QCOMPARE(qRound(a.resolvedProfile().duration.value()), 500);
    }

    // ─── Live-rebind signal coverage ───

    /// Regression: live-rebind must emit `profileChanged` so QML
    /// observers with `onProfileChanged: …` see the rebind. Prior to
    /// the fix, the queued lambdas wired from `profileChanged(path)`
    /// and `profilesReloaded()` updated the resolved profile silently
    /// — QML authors would see their onProfileChanged handler run on
    /// the initial setProfile but never again on live reloads.
    ///
    /// Same queued-connection caveat as `testProfilePathLiveRebinds`
    /// — use `QTRY_COMPARE` to spin the event loop so the queued
    /// connection fires before we read the spy count.
    void testLiveRebindEmitsProfileChanged()
    {
        // Initial profile registration + setProfile. One direct-setter
        // profileChanged emit fires here.
        Profile initial;
        initial.duration = 100.0;
        m_registry.registerProfile(QStringLiteral("live"), initial);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("live"));
        QCOMPARE(a.duration(), 100);

        // Attach spy AFTER the initial setProfile so we only count the
        // live-rebind emit. The fix under test is that the queued
        // lambda (connected via Qt::QueuedConnection inside
        // rebindToRegistryPath) MUST emit profileChanged after it
        // re-resolves and installs the new profile — without this
        // emit, the spy stays at zero and QML observers never see the
        // update.
        QSignalSpy spy(&a, &PhosphorMotionResolver::profileChanged);
        QCOMPARE(spy.count(), 0);

        // Re-register with different params — registry emits
        // profileChanged(path), our queued lambda fires.
        Profile updated;
        updated.duration = 500.0;
        m_registry.registerProfile(QStringLiteral("live"), updated);
        QTRY_COMPARE(a.duration(), 500);
        QVERIFY2(spy.count() >= 1, "profileChanged must fire when the bound profile is live-reloaded");
    }

    /// Companion: `profilesReloaded` bulk-signal path must also emit
    /// `profileChanged`. Covers the `reloadAll` / `clear` paths that
    /// `PhosphorProfileRegistry` fires for wholesale mutation.
    void testReloadEmitsProfileChanged()
    {
        Profile initial;
        initial.duration = 100.0;
        m_registry.registerProfile(QStringLiteral("bulk"), initial);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("bulk"));

        QSignalSpy spy(&a, &PhosphorMotionResolver::profileChanged);
        QCOMPARE(spy.count(), 0);

        // reloadAll fires profilesReloaded — the bulk-signal path
        // our queued lambda wires to. The lambda must emit
        // profileChanged.
        QHash<QString, Profile> all;
        Profile updated;
        updated.duration = 600.0;
        all.insert(QStringLiteral("bulk"), updated);
        m_registry.reloadAll(all);

        QTRY_COMPARE(a.duration(), 600);
        QVERIFY2(spy.count() >= 1, "profileChanged must fire on reloadAll / profilesReloaded-triggered rebinds");
    }

    // ─── Curve resolution and change signals ───

    /// A cubic-bezier profile curve becomes one BezierSpline segment with
    /// the same two control points, ending at (1, 1).
    void testCubicBezierCurveResolvesToOneExactSegment()
    {
        const std::optional<Easing> bezier = Easing::tryParse(QStringLiteral("0.2,0.9,0.3,1.4"));
        QVERIFY(bezier.has_value());
        QCOMPARE(bezier->type, Easing::Type::CubicBezier);
        Profile p;
        p.curve = std::make_shared<Easing>(*bezier);
        p.duration = 320.0;
        m_registry.registerProfile(QStringLiteral("test.bezier"), p);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("test.bezier"));

        QCOMPARE(a.duration(), 320);
        QCOMPARE(a.easing().type(), QEasingCurve::BezierSpline);
        const QVector<QPointF> spline = a.easing().toCubicSpline();
        QCOMPARE(spline.size(), 3);
        QCOMPARE(spline.at(0), QPointF(0.2, 0.9));
        QCOMPARE(spline.at(1), QPointF(0.3, 1.4));
        QCOMPARE(spline.at(2), QPointF(1.0, 1.0));
    }

    /// With no profile, the easing is the library default OutCubic, not
    /// the InOutQuad default of Qt Quick.
    void testDefaultEasingIsLibraryDefaultCurve()
    {
        PhosphorMotionResolver a;
        QCOMPARE(a.easing(), PhosphorMotionResolver::easingFor(Profile{}));
        const auto fallback = defaultFallbackCurve();
        const auto* easing = dynamic_cast<const Easing*>(fallback.get());
        QVERIFY(easing);
        const QVector<QPointF> spline = a.easing().toCubicSpline();
        QCOMPARE(spline.size(), 3);
        QCOMPARE(spline.at(0), QPointF(easing->x1, easing->y1));
        QCOMPARE(spline.at(1), QPointF(easing->x2, easing->y2));
    }

    /// The override changes the duration and keeps the curve of the
    /// profile. durationChanged fires only when the duration changes, and
    /// easingChanged does not fire for an override.
    void testDurationOverrideKeepsCurveAndSignalsOnChangeOnly()
    {
        Profile p;
        p.curve = std::make_shared<Spring>(12.0, 0.6);
        p.duration = 400.0;
        m_registry.registerProfile(QStringLiteral("test.spring.override"), p);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("test.spring.override"));
        const QEasingCurve springEasing = a.easing();

        QSignalSpy durationSpy(&a, &PhosphorMotionResolver::durationChanged);
        QSignalSpy easingSpy(&a, &PhosphorMotionResolver::easingChanged);

        a.setDurationOverride(120);
        QCOMPARE(a.duration(), 120);
        QCOMPARE(a.easing(), springEasing);
        QCOMPARE(durationSpy.count(), 1);
        QCOMPARE(easingSpy.count(), 0);

        // An override equal to the profile's duration changes nothing visible.
        a.setDurationOverride(400);
        a.setDurationOverride(-1);
        QCOMPARE(a.duration(), 400);
        QCOMPARE(durationSpy.count(), 2);
        QCOMPARE(easingSpy.count(), 0);
    }

    /// A registry edit at an ancestor path reaches a resolver bound to a
    /// leaf, and an edit at a sibling whose name only shares a prefix does
    /// not.
    void testAncestorEditRebindsAndPrefixSiblingDoesNot()
    {
        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("popup.picker.show"));
        QCOMPARE(a.duration(), qRound(Profile::DefaultDuration));

        Profile sibling;
        sibling.duration = 900.0;
        m_registry.registerProfile(QStringLiteral("pop"), sibling);
        QCoreApplication::processEvents();
        QCOMPARE(a.duration(), qRound(Profile::DefaultDuration));

        Profile parent;
        parent.duration = 275.0;
        m_registry.registerProfile(QStringLiteral("popup"), parent);
        QTRY_COMPARE(a.duration(), 275);
    }

    /// A rebind changes the easing of the next start: the resolver emits
    /// easingChanged and durationChanged when the registry changes the curve
    /// and the duration of the bound path.
    void testLiveRebindChangesCurveAndDuration()
    {
        Profile initial;
        initial.duration = 100.0;
        m_registry.registerProfile(QStringLiteral("live.curve"), initial);

        PhosphorMotionResolver a;
        a.setProfile(QStringLiteral("live.curve"));
        const QEasingCurve before = a.easing();
        QSignalSpy easingSpy(&a, &PhosphorMotionResolver::easingChanged);
        QSignalSpy durationSpy(&a, &PhosphorMotionResolver::durationChanged);

        Profile updated;
        updated.duration = 250.0;
        updated.curve = std::make_shared<Spring>(14.0, 0.5);
        m_registry.registerProfile(QStringLiteral("live.curve"), updated);

        QTRY_COMPARE(a.duration(), 250);
        QVERIFY(a.easing() != before);
        QCOMPARE(a.easing().toCubicSpline().size(), 3 * PhosphorMotionResolver::kBezierSplineSegments);
        QCOMPARE(easingSpy.count(), 1);
        QCOMPARE(durationSpy.count(), 1);
    }

    // ─── Meta ───

    void testMetaObjectProperties()
    {
        const QMetaObject* mo = &PhosphorMotionResolver::staticMetaObject;
        QVERIFY(mo->indexOfProperty("profile") >= 0);
        QVERIFY(mo->indexOfProperty("durationOverride") >= 0);
        QVERIFY(mo->indexOfProperty("duration") >= 0);
        QVERIFY(mo->indexOfProperty("easing") >= 0);
    }
};

QTEST_MAIN(TestPhosphorMotionResolver)
#include "test_phosphormotionresolver.moc"
