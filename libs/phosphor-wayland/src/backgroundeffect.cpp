// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/BackgroundEffect.h>

#include "backgroundeffect_internal.h"
#include "qpa/background_effect_protocol.h"
#include "qtwaylanddisplay_internal.h"

#include <QCoreApplication>
#include <QEvent>
#include <QGlobalStatic>
#include <QGuiApplication>
#include <QHash>
#include <QLoggingCategory>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QThread>
#include <QWindow>
// Private Qt Wayland: no public API gives the wl_surface of a QWindow with its lifetime signals, or the
// wl_compositor of Qt's connection.
#include <QtWaylandClient/private/qwaylandsurface_p.h>
#include <QtWaylandClient/private/qwaylandwindow_p.h>

Q_LOGGING_CATEGORY(lcBackgroundEffect, "phosphorwayland.backgroundeffect")

namespace PhosphorWayland {

namespace {

QPointer<BackgroundEffect> s_instance;
// What blurSupportedChanged last said, and what isBlurSupported() answers. A
// capabilities event that changes nothing about blur (a future capability
// bit) emits nothing.
bool s_reportedSupport = false;

class WindowBlur;
// GUI-thread-only flat lookup table mapping windows to their active WindowBlur
// helpers. Avoids QObject::findChild() linear child walks on every blurRegion()
// and setBlurRegion() call, and limits capability updates to blurred windows.
using WindowBlurRegistry = QHash<const QWindow*, WindowBlur*>;
Q_GLOBAL_STATIC(WindowBlurRegistry, s_windowBlurs)

// The binding of the process's instance. Null while there is none.
BackgroundEffectBinding* s_binding = nullptr;

ext_background_effect_manager_v1* blurManager()
{
    return s_binding ? PhosphorWayland::blurManager(*s_binding) : nullptr;
}

BlurSupport currentBlurSupport()
{
    return s_binding ? blurSupport(*s_binding) : BlurSupport::Unsupported;
}

void backgroundEffectCapabilitiesChanged(void* data);

/// One window's blur request and the protocol object that carries it. A child
/// of the window, so it goes with it. Tracks the window's platform window and
/// that platform window's wl_surface, which Qt replaces on hide and show, and
/// keeps exactly one ext_background_effect_surface_v1 on the live surface
/// while there is a region to send: the protocol makes a second one on the
/// same surface a fatal error.
class WindowBlur : public QObject
{
    Q_OBJECT

public:
    explicit WindowBlur(QWindow* window)
        : QObject(window)
        , m_window(window)
    {
        if (!s_windowBlurs.isDestroyed()) {
            s_windowBlurs->insert(window, this);
        }
        window->installEventFilter(this);
        hookPlatformWindow();
    }

    ~WindowBlur() override
    {
        if (s_windowBlurs.exists()) {
            s_windowBlurs->remove(m_window);
        }
        destroyEffect();
    }

    static WindowBlur* of(const QWindow* window)
    {
        return s_windowBlurs.exists() ? s_windowBlurs->value(window, nullptr) : nullptr;
    }

    QRegion region() const
    {
        return m_region;
    }

    void setRegion(const QRegion& region)
    {
        if (m_region == region && upToDate()) {
            return;
        }
        m_region = region;
        apply();
    }

    /// Bring the protocol state in line with the region and the compositor's
    /// support. Safe to call at any time, any number of times.
    void apply()
    {
        hookPlatformWindow();
        ::wl_surface* surface = currentSurface();
        const BlurSupport support = currentBlurSupport();
        // An effect object belongs to one surface and to the manager that
        // made it. A new manager (after the compositor replaced the global)
        // makes a new one once its capabilities say it blurs: the protocol
        // allows one per surface, so the old one goes first.
        if (m_effect
            && (m_effectSurface != surface
                || (support == BlurSupport::Supported && m_effectGeneration != s_binding->generation))) {
            destroyEffect();
        }
        if (!surface) {
            return; // Sent from wlSurfaceCreated once there is one.
        }
        if (m_region.isEmpty() || support == BlurSupport::Unsupported) {
            if (m_effect) {
                // Destroying the object removes the effect on the next commit.
                destroyEffect();
                m_window->requestUpdate();
            }
            return;
        }
        // While the capabilities of a new manager are on their way, an
        // existing effect object stays and takes the new region. The
        // capabilities apply again when they arrive.
        if (support == BlurSupport::Unknown && !m_effect) {
            return;
        }
        QtWaylandClient::QWaylandDisplay* display = qtWaylandDisplay();
        QtWayland::wl_compositor* compositor = display ? display->compositor() : nullptr;
        if (!compositor) {
            return;
        }
        if (!m_effect) {
            m_effect = ext_background_effect_manager_v1_get_background_effect(blurManager(), surface);
            m_effectSurface = surface;
            m_effectGeneration = s_binding->generation;
        }
        // Window-local to surface-local: a window with client-side decorations
        // has its content inset in the surface by the decoration margins.
        const QMargins margins = m_waylandWindow->windowContentMargins();
        ::wl_region* wlRegion = compositor->create_region();
        for (const QRect& rect : m_region) {
            wl_region_add(wlRegion, rect.x() + margins.left(), rect.y() + margins.top(), rect.width(), rect.height());
        }
        ext_background_effect_surface_v1_set_blur_region(m_effect, wlRegion);
        wl_region_destroy(wlRegion);
        m_appliedMargins = margins;
        qCDebug(lcBackgroundEffect) << "blur region" << m_region << "for" << m_window;
        // The region is double-buffered surface state: it takes effect on the
        // next commit, which the next frame makes.
        m_window->requestUpdate();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_window && event->type() == QEvent::PlatformSurface) {
            switch (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType()) {
            case QPlatformSurfaceEvent::SurfaceCreated:
                apply();
                break;
            case QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed:
                destroyEffect();
                unhookPlatformWindow();
                break;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    /// Whether the protocol state already matches m_region, so that apply()
    /// would change nothing.
    bool upToDate()
    {
        if (!m_window->handle() && !m_effect) {
            return true;
        }
        hookPlatformWindow();
        ::wl_surface* surface = currentSurface();
        if (!surface || m_region.isEmpty()) {
            return !m_effect;
        }
        switch (currentBlurSupport()) {
        case BlurSupport::Unsupported:
            return !m_effect;
        case BlurSupport::Unknown:
            return !m_effect
                || (m_effectSurface == surface && m_appliedMargins == m_waylandWindow->windowContentMargins());
        case BlurSupport::Supported:
            break;
        }
        return m_effect && m_effectSurface == surface && m_effectGeneration == s_binding->generation
            && m_appliedMargins == m_waylandWindow->windowContentMargins();
    }

    ::wl_surface* currentSurface() const
    {
        // waylandSurface(), not wlSurface(): the latter takes the window's
        // surface lock, which Qt can hold while it emits the surface signals.
        QtWaylandClient::QWaylandSurface* surface = m_waylandWindow ? m_waylandWindow->waylandSurface() : nullptr;
        return surface ? surface->object() : nullptr;
    }

    void hookPlatformWindow()
    {
        auto* waylandWindow = dynamic_cast<QtWaylandClient::QWaylandWindow*>(m_window->handle());
        if (waylandWindow == m_waylandWindow) {
            return;
        }
        unhookPlatformWindow();
        m_waylandWindow = waylandWindow;
        if (!waylandWindow) {
            return;
        }
        m_surfaceCreated = connect(waylandWindow, &QtWaylandClient::QWaylandWindow::wlSurfaceCreated, this,
                                   &WindowBlur::apply, Qt::DirectConnection);
        // Direct, and nothing but the destroy: Qt emits this right after it
        // destroys the surface. Only the destroy request may follow.
        m_surfaceDestroyed = connect(waylandWindow, &QtWaylandClient::QWaylandWindow::wlSurfaceDestroyed, this,
                                     &WindowBlur::destroyEffect, Qt::DirectConnection);
    }

    void unhookPlatformWindow()
    {
        QObject::disconnect(m_surfaceCreated);
        QObject::disconnect(m_surfaceDestroyed);
        m_waylandWindow = nullptr;
    }

    void destroyEffect()
    {
        if (!m_effect) {
            return;
        }
        ext_background_effect_surface_v1_destroy(m_effect);
        m_effect = nullptr;
        m_effectSurface = nullptr;
        m_effectGeneration = 0;
        m_appliedMargins = QMargins();
    }

    QWindow* m_window;
    QRegion m_region;
    QMargins m_appliedMargins;
    QPointer<QtWaylandClient::QWaylandWindow> m_waylandWindow;
    QMetaObject::Connection m_surfaceCreated;
    QMetaObject::Connection m_surfaceDestroyed;
    ext_background_effect_surface_v1* m_effect = nullptr;
    ::wl_surface* m_effectSurface = nullptr;
    /// The BackgroundEffectBinding::generation of the manager that made
    /// m_effect.
    uint64_t m_effectGeneration = 0;
};

} // namespace

BackgroundEffect::BackgroundEffect(QObject* parent)
    : QObject(parent)
    , m_binding(std::make_unique<BackgroundEffectBinding>())
{
    s_instance = this;
    s_reportedSupport = false;
    m_binding->changed = &backgroundEffectCapabilitiesChanged;
    s_binding = m_binding.get();
    QtWaylandClient::QWaylandDisplay* display = qtWaylandDisplay();
    // Qt dispatches its connection on the GUI thread, and the binding is
    // used only there.
    const QCoreApplication* app = QCoreApplication::instance();
    const bool onGuiThread = app && QThread::currentThread() == app->thread();
    Q_ASSERT_X(onGuiThread, "BackgroundEffect", "construct on the GUI thread");
    if (display && !onGuiThread) {
        qCWarning(lcBackgroundEffect) << "BackgroundEffect created off the GUI thread stays inert";
        display = nullptr;
    }
    if (!display) {
        return;
    }
    // The manager is bound through Qt's own registry, not through a shell
    // integration, so blur works on every Qt Wayland window. Nothing waits
    // for the compositor: the bind goes out now, and the capabilities that
    // answer it say whether blur is supported (blurSupportedChanged).
    attachBackgroundEffect(*m_binding, display->wl_display());
    const auto add = [this, display](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
        // Qt makes a new connection when it reconnects to a restarted
        // compositor, and announces its globals before connected().
        if (m_binding->display != display->wl_display()) {
            if (m_binding->display) {
                abandonBackgroundEffect(*m_binding);
            }
            attachBackgroundEffect(*m_binding, display->wl_display());
        }
        addBackgroundEffectGlobal(*m_binding, global.registry, global.id, global.interface.toLatin1().constData(),
                                  global.version);
    };
    for (const auto& global : display->globals()) {
        add(global);
    }
    connect(display, &QtWaylandClient::QWaylandDisplay::globalAdded, this, add);
    // On a reconnect, Qt removes every global of the broken connection
    // first: the binding then abandons that connection with no signal, so a
    // compositor that comes back with blur reports no change.
    connect(display, &QtWaylandClient::QWaylandDisplay::globalRemoved, this,
            [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
                removeBackgroundEffectGlobal(*m_binding, global.id);
            });
    // connected() comes after the globals of a new connection. A connection
    // without the manager has no capabilities to wait for, so blur support
    // ends now. Each window sends its region again when its new surface
    // comes, or when the capabilities arrive (WindowBlur::apply).
    connect(display, &QtWaylandClient::QWaylandDisplay::connected, this, [] {
        backgroundEffectCapabilitiesChanged(nullptr);
    });
}

BackgroundEffect::~BackgroundEffect()
{
    if (s_binding == m_binding.get()) {
        s_binding = nullptr;
    }
    releaseBackgroundEffect(*m_binding);
}

BackgroundEffect* BackgroundEffect::instance()
{
    QCoreApplication* app = QCoreApplication::instance();
    Q_ASSERT_X(qobject_cast<QGuiApplication*>(app), "BackgroundEffect::instance", "requires a QGuiApplication");
    Q_ASSERT(app && QThread::currentThread() == app->thread());
    if (!s_instance) {
        if (!app) {
            qCWarning(lcBackgroundEffect) << "BackgroundEffect::instance() needs a QGuiApplication";
            return nullptr;
        }
        // The constructor sets s_instance.
        new BackgroundEffect(app);
    }
    return s_instance;
}

bool BackgroundEffect::isBlurSupported() const
{
    // What blurSupportedChanged last said: it stands while the capabilities
    // of a new manager are on their way.
    return s_reportedSupport;
}

void BackgroundEffect::setBlurRegion(QWindow* window, const QRegion& region)
{
    if (!window || s_windowBlurs.isDestroyed()) {
        return;
    }
    WindowBlur* blur = WindowBlur::of(window);
    if (!blur) {
        if (region.isEmpty()) {
            return;
        }
        blur = new WindowBlur(window);
    }
    blur->setRegion(region);
}

QRegion BackgroundEffect::blurRegion(const QWindow* window) const
{
    const WindowBlur* blur = window ? WindowBlur::of(window) : nullptr;
    return blur ? blur->region() : QRegion();
}

namespace {

void backgroundEffectCapabilitiesChanged(void*)
{
    if (!s_instance) {
        // Nothing has asked for blur, so no window holds a region to resend.
        return;
    }
    // Resent rather than trusted to survive: a compositor that drops the
    // capability stops applying the effect, and the protocol does not say
    // that regaining it restores the old regions. Only windows with an active
    // WindowBlur helper need updates.
    if (s_windowBlurs.exists()) {
        QList<QPointer<WindowBlur>> blurs;
        blurs.reserve(s_windowBlurs->size());
        for (WindowBlur* blur : std::as_const(*s_windowBlurs)) {
            blurs.append(blur);
        }
        for (const QPointer<WindowBlur>& blur : std::as_const(blurs)) {
            if (blur) {
                blur->apply();
            }
        }
    }
    const BlurSupport support = currentBlurSupport();
    if (support == BlurSupport::Unknown) {
        return;
    }
    const bool supported = support == BlurSupport::Supported;
    if (supported != s_reportedSupport) {
        s_reportedSupport = supported;
        Q_EMIT s_instance->blurSupportedChanged(supported);
    }
}

} // namespace

} // namespace PhosphorWayland

#include "backgroundeffect.moc"
