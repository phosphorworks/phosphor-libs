// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAnimation/PhosphorMotionResolver.h>

#include <PhosphorAnimation/AnimatedValue.h>
#include <PhosphorAnimation/Curve.h>
#include <PhosphorAnimation/Easing.h>
#include <PhosphorAnimation/PhosphorProfileRegistry.h>
#include <PhosphorAnimation/ProfilePaths.h>

#include <QCoreApplication>
#include <QEvent>
#include <QLoggingCategory>
#include <QPointF>

#include <QtMath>

namespace PhosphorAnimation {

namespace {
Q_LOGGING_CATEGORY(lcMotion, "phosphoranimation.qml.motion")

// The library default curve must be a cubic-bezier Easing: easingFor() then installs
// it as one segment, which stays below the 11-segment limit of Qt 6.11. Checked once
// for each process, not once for each resolver.
bool verifyDefaultFallbackCurveIsCubicBezier()
{
    const auto fallback = defaultFallbackCurve();
    const auto* easing = dynamic_cast<const Easing*>(fallback.get());
    if (!easing || easing->type != Easing::Type::CubicBezier) {
        qFatal("PhosphorMotionResolver: defaultFallbackCurve() must be a cubic-bezier Easing");
    }
    return true;
}
} // namespace

PhosphorMotionResolver::PhosphorMotionResolver(QObject* parent)
    : QObject(parent)
{
    [[maybe_unused]] static const bool sVerified = verifyDefaultFallbackCurveIsCubicBezier();

    // With no profile, the animation plays the library default (OutCubic, 150 ms), not
    // the InOutQuad of Qt Quick.
    m_easing = easingFor(m_resolvedProfile);
    m_duration = qRound(m_resolvedProfile.effectiveDuration());
}

PhosphorMotionResolver::~PhosphorMotionResolver()
{
    // Disconnect first, so that no registry signal queues a new call. Then remove the
    // calls that are queued already: each would run on an object that no longer exists.
    disconnectRegistrySignal();
    QCoreApplication::removePostedEvents(this, QEvent::MetaCall);
}

QVariant PhosphorMotionResolver::profile() const
{
    return m_profile;
}

void PhosphorMotionResolver::setProfile(const QVariant& p)
{
    if (m_profile == p) {
        return;
    }
    m_profile = p;
    resolveFromVariant(p);
    Q_EMIT profileChanged();
}

int PhosphorMotionResolver::durationOverride() const
{
    return m_durationOverride;
}

void PhosphorMotionResolver::setDurationOverride(int ms)
{
    if (m_durationOverride == ms) {
        return;
    }
    m_durationOverride = ms;
    // The duration only. The curve does not depend on it, and a slider that drives the
    // override must not sample a spring again on each step.
    updateDuration();
    Q_EMIT durationOverrideChanged();
}

int PhosphorMotionResolver::duration() const
{
    return m_duration;
}

QEasingCurve PhosphorMotionResolver::easing() const
{
    return m_easing;
}

const Profile& PhosphorMotionResolver::resolvedProfile() const
{
    return m_resolvedProfile;
}

void PhosphorMotionResolver::updateDuration()
{
    // An override of 0 or more wins, 0 included (see durationOverride). A negative
    // override uses the duration of the profile.
    const int ms = m_durationOverride >= 0 ? m_durationOverride : qRound(m_resolvedProfile.effectiveDuration());
    if (m_duration == ms) {
        return;
    }
    m_duration = ms;
    Q_EMIT durationChanged();
}

QEasingCurve PhosphorMotionResolver::easingFor(const Profile& profile)
{
    const auto curve = profile.curve ? profile.curve : defaultFallbackCurve();

    QEasingCurve ec(QEasingCurve::BezierSpline);

    // A plain cubic bezier is one segment with its own control points: exact, and no
    // sampling.
    if (const auto* easing = dynamic_cast<const Easing*>(curve.get());
        easing && easing->type == Easing::Type::CubicBezier) {
        ec.addCubicBezierSegment(QPointF(easing->x1, easing->y1), QPointF(easing->x2, easing->y2), QPointF(1.0, 1.0));
        return ec;
    }

    // Every other curve is sampled into kBezierSplineSegments segments.
    constexpr int kSegments = kBezierSplineSegments;
    static_assert(kSegments < 11, "Qt 6.11 setEasing corrupts the heap at 11 or more BezierSpline segments");
    for (int i = 0; i < kSegments; ++i) {
        const qreal t0 = static_cast<qreal>(i) / kSegments;
        const qreal t1 = static_cast<qreal>(i + 1) / kSegments;
        const qreal tMid1 = t0 + (t1 - t0) / 3.0;
        const qreal tMid2 = t0 + 2.0 * (t1 - t0) / 3.0;

        // Bound the control points to the overshoot envelope that AnimatedValue uses, so
        // that a curve overshoots as far in QML as in the compositor.
        const QPointF c1(tMid1, boundCurveProgress(curve->evaluate(tMid1)));
        const QPointF c2(tMid2, boundCurveProgress(curve->evaluate(tMid2)));
        // The last segment ends at exactly (1, 1), also for a spring or an elastic curve
        // that is not 1 at t = 1.
        const QPointF end(t1, (i == kSegments - 1) ? qreal(1.0) : boundCurveProgress(curve->evaluate(t1)));
        ec.addCubicBezierSegment(c1, c2, end);
    }
    return ec;
}

void PhosphorMotionResolver::resolveFromVariant(const QVariant& p)
{
    // An empty path that replaces a bound path is almost always a QML mistake, so it
    // gets a warning. An empty path at startup, before a binding has a value, does not.
    const QString priorPath = m_boundPath;

    disconnectRegistrySignal();
    m_boundPath.clear();

    // Compare the type id: canConvert<PhosphorProfile>() also accepts an int.
    if (p.typeId() == qMetaTypeId<PhosphorProfile>()) {
        applyResolvedProfile(p.value<PhosphorProfile>().value());
        return;
    }

    if (p.typeId() == QMetaType::QString) {
        const QString path = p.toString();
        if (path.isEmpty() && !priorPath.isEmpty()) {
            qCWarning(lcMotion).nospace()
                << "setProfile: empty path replaces previous binding '" << priorPath << "' — using library defaults";
        }
        rebindToRegistryPath(path);
        return;
    }

    // Any other value is a QML mistake (a misspelled property, a number). Warn, and use
    // the library default.
    qCWarning(lcMotion) << "setProfile: unrecognized QVariant shape" << p << "— falling back to default profile";
    applyResolvedProfile(Profile{});
}

void PhosphorMotionResolver::rebindToRegistryPath(const QString& path)
{
    // An empty path subscribes to nothing: every registry event with an empty path
    // would otherwise match it.
    if (path.isEmpty()) {
        applyResolvedProfile(Profile{});
        return;
    }

    m_boundPath = path;

    // Null only in a test without a registry. A program publishes its registry before
    // QML evaluates a binding.
    auto* registry = PhosphorProfileRegistry::defaultRegistry();
    if (!registry) {
        applyResolvedProfile(Profile{});
        return;
    }

    // With inheritance, so that an edit at `popup` reaches `popup.layoutPicker.show`.
    applyResolvedProfile(registry->resolveWithInheritance(path));

    // profileChanged(path) carries each edit of one path. profilesReloaded() carries
    // reloadAll() and clear(), which name no path.
    //
    // Queued: the registry may emit from any thread, and the resolver changes properties
    // that QML reads on the thread of this object. Each call reads the registry again,
    // so a registry that was replaced in the meantime is never used after it is freed.
    m_registryChangedConnection = connect(
        registry, &PhosphorProfileRegistry::profileChanged, this,
        [this](const QString& changedPath) {
            if (!isAncestorOrSelf(changedPath, m_boundPath)) {
                return;
            }
            auto* current = PhosphorProfileRegistry::defaultRegistry();
            applyResolvedProfile(current ? current->resolveWithInheritance(m_boundPath) : Profile{});
            // QML code with `onProfileChanged` sees a live update like a new value.
            Q_EMIT profileChanged();
        },
        Qt::QueuedConnection);
    m_registryReloadedConnection = connect(
        registry, &PhosphorProfileRegistry::profilesReloaded, this,
        [this]() {
            auto* current = PhosphorProfileRegistry::defaultRegistry();
            applyResolvedProfile(current ? current->resolveWithInheritance(m_boundPath) : Profile{});
            Q_EMIT profileChanged();
        },
        Qt::QueuedConnection);
}

bool PhosphorMotionResolver::isAncestorOrSelf(const QString& candidate, const QString& descendant)
{
    if (candidate == descendant) {
        return true;
    }
    if (candidate == ProfilePaths::Global) {
        return !descendant.isEmpty();
    }
    // A strict ancestor is a prefix that ends at a dot: `pop` is not an ancestor of
    // `popup`.
    if (descendant.size() <= candidate.size() + 1) {
        return false;
    }
    return descendant.startsWith(candidate) && descendant.at(candidate.size()) == QLatin1Char('.');
}

void PhosphorMotionResolver::disconnectRegistrySignal()
{
    if (m_registryChangedConnection) {
        QObject::disconnect(m_registryChangedConnection);
        m_registryChangedConnection = {};
    }
    if (m_registryReloadedConnection) {
        QObject::disconnect(m_registryReloadedConnection);
        m_registryReloadedConnection = {};
    }
}

void PhosphorMotionResolver::applyResolvedProfile(const Profile& p)
{
    m_resolvedProfile = p;
    QEasingCurve easing = easingFor(m_resolvedProfile);
    if (easing != m_easing) {
        m_easing = std::move(easing);
        Q_EMIT easingChanged();
    }
    updateDuration();
}

} // namespace PhosphorAnimation
