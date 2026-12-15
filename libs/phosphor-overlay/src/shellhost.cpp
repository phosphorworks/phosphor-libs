// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorOverlay/ShellHost.h>

#include <PhosphorAnimation/SurfaceAnimator.h>
#include <PhosphorLayer/ILayerShellTransport.h>
#include <PhosphorLayer/Surface.h>

#include <QChar>
#include <QLatin1StringView>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegion>

#include <charconv>
#include <utility>

namespace PhosphorOverlay {

PhosphorLayer::Role makePerInstanceRole(const PhosphorLayer::Role& base, QStringView screenId, quint64 generation)
{
    char digits[24];
    const auto [ptr, ec] = std::to_chars(digits, digits + sizeof(digits), static_cast<unsigned long long>(generation));
    const auto digitLen = (ec == std::errc{}) ? static_cast<qsizetype>(ptr - digits) : qsizetype(0);

    QString prefix;
    prefix.reserve(base.scopePrefix.size() + 1 + screenId.size() + 1 + digitLen);
    prefix.append(base.scopePrefix);
    prefix.append(QLatin1Char('-'));
    prefix.append(screenId);
    prefix.append(QLatin1Char('-'));
    prefix.append(QLatin1StringView(digits, digitLen));
    return base.withScopePrefix(std::move(prefix));
}

ShellHost::ShellHost(QObject* parent)
    : QObject(parent)
{
}

ShellHost::~ShellHost()
{
    // Surfaces still mapped must have deleteLater scheduled so the Qt event
    // loop unmaps them cleanly and consumers drop borrowed pointers.
    // destroyShell gates PreDestroyCallback on shellSurface != nullptr, so
    // already-drained entries skip the callback.
    const QStringList keys = m_store.screenIds();
    for (const QString& key : keys) {
        destroyShell(key);
    }
    m_store.clear();
}

void ShellHost::setSurfaceFactory(SurfaceFactory factory)
{
    m_surfaceFactory = std::move(factory);
}

void ShellHost::setPostCreateCallback(PostCreateCallback callback)
{
    m_postCreateCallback = std::move(callback);
}

void ShellHost::setPreDestroyCallback(PreDestroyCallback callback)
{
    m_preDestroyCallback = std::move(callback);
}

void ShellHost::setSurfaceAnimator(PhosphorAnimationLayer::SurfaceAnimator* animator)
{
    m_surfaceAnimator = animator;
}

ShellHandle ShellHost::handleFor(QStringView screenId) const noexcept
{
    return m_store.handleFor(screenId);
}

ShellState* ShellHost::stateForHandle(ShellHandle handle) noexcept
{
    return m_store.stateFor(handle);
}

const ShellState* ShellHost::stateForHandle(ShellHandle handle) const noexcept
{
    return m_store.stateFor(handle);
}

ShellState* ShellHost::ensureShell(const QString& screenId, QScreen* physScreen)
{
    if (const ShellHandle existingHandle = m_store.handleFor(screenId); existingHandle.isValid()) {
        if (ShellState* existing = m_store.stateFor(existingHandle); existing && existing->m_shellSurface) {
            existing->m_physScreen = physScreen;
            existing->m_shellWindow = existing->m_shellSurface->window();
            existing->m_shellRoot = existing->m_shellSurface->rootItem();
            return existing;
        }
    }

    // Sticky-failure short-circuit: return the existing zeroed state when
    // present so callers holding a pointer do not see it disappear.
    if (m_store.hasFailure(screenId)) {
        return m_store.stateFor(screenId);
    }

    if (!m_surfaceFactory) {
        return nullptr;
    }

    const QPointer<ShellHost> selfGuard(this);
    const QString keyCopy = screenId;
    const SurfaceFactory factory = m_surfaceFactory;
    PhosphorLayer::Surface* surface = factory(keyCopy, physScreen);
    if (!selfGuard) {
        if (surface) {
            surface->deleteLater();
        }
        return nullptr;
    }
    if (!surface) {
        m_store.markFailure(keyCopy);
        return m_store.stateFor(keyCopy);
    }

    const ShellHandle handle = m_store.getOrCreateHandle(keyCopy);
    ShellState* state = m_store.stateFor(handle);
    if (!state) {
        surface->deleteLater();
        return nullptr;
    }
    if (state->m_shellSurface) {
        if (state->m_shellSurface != surface) {
            surface->deleteLater();
        }
        return state;
    }

    state->m_shellSurface = surface;
    state->m_shellWindow = surface->window();
    state->m_shellRoot = surface->rootItem();
    state->m_physScreen = physScreen;
    m_store.setFlag(handle, ShellHot::FlagLive, true);
    m_store.setFlag(handle, ShellHot::FlagAwaitingFirstFrame, false);
    m_store.setFlag(handle, ShellHot::FlagKeyboardGrabDeferred, false);

    // First-frame tracking for syncSurfaceState's keyboard grab. Watchers
    // capture the generational ShellHandle and monotonic epochs so rekey
    // stays valid while removeState, hide/show remaps, and surface rebuilds
    // drop stale queued render-thread deliveries.
    QObject::disconnect(state->m_surfaceStateWatch);
    QObject::disconnect(state->m_firstFrameWatch);
    state->m_firstFrameWatch = {};
    const uint64_t surfaceEpoch = ++state->m_surfaceEpoch;
    ++state->m_frameWatchEpoch;
    state->m_surfaceStateWatch = connect(
        surface, &PhosphorLayer::Surface::stateChanged, this,
        [this, handle, surfaceEpoch](PhosphorLayer::Surface::State newState) {
            ShellState* live = m_store.stateFor(handle);
            if (!live || live->m_surfaceEpoch != surfaceEpoch || m_store.testFlag(handle, ShellHot::FlagDestroying)) {
                return;
            }
            const uint64_t frameEpoch = ++live->m_frameWatchEpoch;
            QObject::disconnect(live->m_firstFrameWatch);
            live->m_firstFrameWatch = {};
            const bool awaiting = (newState == PhosphorLayer::Surface::State::Shown);
            m_store.setFlag(handle, ShellHot::FlagAwaitingFirstFrame, awaiting);
            if (!awaiting) {
                // A hide (or failure) cancels a grab still waiting to land.
                m_store.setFlag(handle, ShellHot::FlagKeyboardGrabDeferred, false);
                return;
            }
            if (!live->m_shellWindow) {
                m_store.setFlag(handle, ShellHot::FlagAwaitingFirstFrame, false);
                return;
            }
            // frameSwapped runs on the render thread and queues onto the host
            // thread. Checking frameEpoch drops events queued before a hide or
            // rebuild.
            live->m_firstFrameWatch =
                connect(live->m_shellWindow, &QQuickWindow::frameSwapped, this, [this, handle, frameEpoch]() {
                    ShellState* current = m_store.stateFor(handle);
                    if (!current || current->m_frameWatchEpoch != frameEpoch
                        || m_store.testFlag(handle, ShellHot::FlagDestroying)) {
                        return;
                    }
                    QObject::disconnect(current->m_firstFrameWatch);
                    current->m_firstFrameWatch = {};
                    m_store.setFlag(handle, ShellHot::FlagAwaitingFirstFrame, false);
                    if (!m_store.testFlag(handle, ShellHot::FlagKeyboardGrabDeferred)) {
                        return;
                    }
                    m_store.setFlag(handle, ShellHot::FlagKeyboardGrabDeferred, false);
                    if (current->m_shellSurface && current->m_shellSurface->isLogicallyShown()) {
                        if (auto* transport = current->m_shellSurface->transport()) {
                            transport->setKeyboardInteractivity(PhosphorLayer::KeyboardInteractivity::Exclusive);
                        }
                    }
                });
        });

    if (m_postCreateCallback) {
        const PostCreateCallback postCreate = m_postCreateCallback;
        postCreate(keyCopy, *state);
        if (!selfGuard) {
            return nullptr;
        }
        return m_store.stateFor(handle);
    }

    return state;
}

void ShellHost::destroyShell(const QString& screenId)
{
    const ShellHandle handle = m_store.handleFor(screenId);
    ShellState* state = m_store.stateFor(handle);
    if (!state) {
        return;
    }

    const QPointer<ShellHost> selfGuard(this);
    const QString keyCopy = screenId;
    PhosphorLayer::Surface* const expectedSurface = state->m_shellSurface;
    // Gate PreDestroyCallback on shellSurface non-null and FlagDestroying unset
    // so already-drained entries and reentrant teardown skip the callback.
    if (expectedSurface && m_preDestroyCallback && !m_store.testFlag(handle, ShellHot::FlagDestroying)) {
        m_store.setFlag(handle, ShellHot::FlagDestroying, true);
        const PreDestroyCallback preDestroy = m_preDestroyCallback;
        preDestroy(keyCopy);
        if (!selfGuard) {
            return;
        }
        state = m_store.stateFor(handle);
        if (!state || !m_store.testFlag(handle, ShellHot::FlagDestroying) || state->m_shellSurface != expectedSurface) {
            return;
        }
    }

    QObject::disconnect(state->m_surfaceStateWatch);
    QObject::disconnect(state->m_firstFrameWatch);
    state->m_surfaceStateWatch = {};
    state->m_firstFrameWatch = {};
    ++state->m_surfaceEpoch;
    ++state->m_frameWatchEpoch;

    PhosphorLayer::Surface* const surface = std::exchange(state->m_shellSurface, nullptr);
    state->m_shellWindow = nullptr;
    state->m_shellRoot = nullptr;
    state->m_physScreen = nullptr;
    state->slots.clear();
    m_store.setFlag(handle, ShellHot::FlagDestroying, false);
    m_store.setFlag(handle, ShellHot::FlagLive, false);
    m_store.setFlag(handle, ShellHot::FlagAwaitingFirstFrame, false);
    m_store.setFlag(handle, ShellHot::FlagKeyboardGrabDeferred, false);

    if (surface) {
        if (auto* transport = surface->transport()) {
            transport->setKeyboardInteractivity(PhosphorLayer::KeyboardInteractivity::None);
        }
        surface->deleteLater();
    }
}

void ShellHost::syncSurfaceState(const QString& screenId, const SurfaceStateWants& wants)
{
    const ShellHandle handle = m_store.handleFor(screenId);
    ShellState* state = m_store.stateFor(handle);
    if (!state || !state->m_shellSurface || !state->m_shellWindow
        || m_store.testFlag(handle, ShellHot::FlagDestroying)) {
        return;
    }

    const QPointer<ShellHost> selfGuard(this);
    if (wants.visible && !state->m_shellSurface->isLogicallyShown()) {
        state->m_shellSurface->show();
    } else if (!wants.visible && state->m_shellSurface->isLogicallyShown()) {
        state->m_shellSurface->hide();
    }
    if (!selfGuard) {
        return;
    }
    state = m_store.stateFor(handle);
    if (!state || !state->m_shellSurface || !state->m_shellWindow
        || m_store.testFlag(handle, ShellHot::FlagDestroying)) {
        return;
    }

    const bool shown = wants.visible && state->m_shellSurface->isLogicallyShown();
    const bool wantTransparent = !(shown && wants.inputGrabbing);
    if (state->m_shellWindow->flags().testFlag(Qt::WindowTransparentForInput) != wantTransparent) {
        state->m_shellWindow->setFlag(Qt::WindowTransparentForInput, wantTransparent);
    }
    state->m_shellWindow->setMask(QRegion());

    const bool wantGrab = shown && wants.keyboardGrabbing;
    const bool deferred = wantGrab && m_store.testFlag(handle, ShellHot::FlagAwaitingFirstFrame);
    m_store.setFlag(handle, ShellHot::FlagKeyboardGrabDeferred, deferred);
    if (auto* transport = state->m_shellSurface->transport()) {
        transport->setKeyboardInteractivity((wantGrab && !deferred) ? PhosphorLayer::KeyboardInteractivity::Exclusive
                                                                    : PhosphorLayer::KeyboardInteractivity::None);
    }
}

bool ShellHost::rekey(const QString& oldKey, const QString& newKey)
{
    return m_store.rekey(oldKey, newKey);
}

void ShellHost::registerConfigForRole(const PhosphorLayer::Role& role,
                                      PhosphorAnimationLayer::SurfaceAnimator::Config config)
{
    if (!m_surfaceAnimator) {
        return;
    }
    m_surfaceAnimator->registerConfigForRole(role, std::move(config));
}

void ShellHost::hideSlot(const QString& screenId, const QString& slotKey, std::function<void()> completion)
{
    if (!m_surfaceAnimator || screenId.isEmpty() || slotKey.isEmpty()) {
        return;
    }
    auto runCompletion = [](std::function<void()>&& cb) {
        if (cb) {
            auto local = std::move(cb);
            local();
        }
    };
    ShellState* state = m_store.stateFor(screenId);
    if (!state || !state->m_shellSurface) {
        runCompletion(std::move(completion));
        return;
    }
    auto slotIt = state->slots.constFind(slotKey);
    if (slotIt == state->slots.cend()) {
        runCompletion(std::move(completion));
        return;
    }
    auto* item = slotIt.value().item.data();
    if (!item || !item->isVisible()) {
        runCompletion(std::move(completion));
        return;
    }
    m_surfaceAnimator->beginHide(state->m_shellSurface, item, slotIt.value().role, std::move(completion));
}

ShellState& ShellHost::getOrCreateStateFor(const QString& screenId)
{
    const ShellHandle handle = m_store.getOrCreateHandle(screenId);
    return *m_store.stateFor(handle);
}

const ShellState* ShellHost::stateFor(const QString& screenId) const
{
    return m_store.stateFor(screenId);
}

bool ShellHost::hasState(const QString& screenId) const
{
    return m_store.hasState(screenId);
}

void ShellHost::removeState(const QString& screenId)
{
    const ShellHandle handle = m_store.handleFor(screenId);
    ShellState* state = m_store.stateFor(handle);
    if (!state) {
        return;
    }
    const QPointer<ShellHost> selfGuard(this);
    const QString keyCopy = screenId;
    if (state->m_shellSurface) {
        destroyShell(keyCopy);
        if (!selfGuard) {
            return;
        }
        state = m_store.stateFor(handle);
        if (!state || state->m_shellSurface || m_store.testFlag(handle, ShellHot::FlagDestroying)) {
            return;
        }
    }
    if (m_store.remove(handle)) {
        m_store.clearFailure(keyCopy);
    }
}

QStringList ShellHost::screenIds() const
{
    return m_store.screenIds();
}

void ShellHost::markFailure(const QString& screenId)
{
    m_store.markFailure(screenId);
}

void ShellHost::clearFailure(const QString& screenId)
{
    m_store.clearFailure(screenId);
}

bool ShellHost::hasFailure(const QString& screenId) const
{
    return m_store.hasFailure(screenId);
}

QStringList ShellHost::failureScreenIds() const
{
    return m_store.failureScreenIds();
}

} // namespace PhosphorOverlay
