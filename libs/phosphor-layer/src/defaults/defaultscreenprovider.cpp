// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayer/defaults/DefaultScreenProvider.h>

#include "../internal.h"

#include <QGuiApplication>
#include <QList>
#include <QScreen>
#include <QTimer>

#include <cstdint>

namespace PhosphorLayer {

class DefaultScreenProvider::Impl
{
public:
    enum PendingFlag : std::uint8_t {
        PendingNone = 0,
        PendingScreens = 1u << 0,
        PendingFocus = 1u << 1,
        PendingPrimary = 1u << 2,
    };

    explicit Impl(DefaultScreenProvider* q)
        : m_notifier(new ScreenProviderNotifier(q))
    {
    }

    bool hasHookedScreen(QScreen* s) const noexcept
    {
        return m_hookedScreens.contains(s);
    }

    void removeHookedScreen(QScreen* s)
    {
        const qsizetype idx = m_hookedScreens.indexOf(s);
        if (idx < 0) {
            return;
        }
        const qsizetype last = m_hookedScreens.size() - 1;
        if (idx != last) {
            m_hookedScreens[idx] = m_hookedScreens.at(last);
        }
        m_hookedScreens.pop_back();
    }

    ScreenProviderNotifier* const m_notifier;
    // Flat contiguous screen pointer array with swap-and-pop removal.
    QList<QScreen*> m_hookedScreens;
    std::uint8_t m_pendingFlags = PendingNone;
};

DefaultScreenProvider::DefaultScreenProvider(QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>(this))
{
    // Coalesce bursts of screensChanged/focusChanged emissions onto a single
    // event-loop tick. Qt emits screenAdded + primaryScreenChanged (and
    // occasionally multiple geometryChanged signals) for one physical
    // hot-plug event; consumers binding expensive rebuilds should see that
    // as a single logical change.
    auto scheduleScreens = [this] {
        if ((m_impl->m_pendingFlags & Impl::PendingScreens) != 0) {
            return;
        }
        m_impl->m_pendingFlags |= Impl::PendingScreens;
        QTimer::singleShot(0, this, [this] {
            m_impl->m_pendingFlags &= static_cast<std::uint8_t>(~Impl::PendingScreens);
            Q_EMIT m_impl->m_notifier->screensChanged();
        });
    };
    auto scheduleFocus = [this] {
        if ((m_impl->m_pendingFlags & Impl::PendingFocus) != 0) {
            return;
        }
        m_impl->m_pendingFlags |= Impl::PendingFocus;
        QTimer::singleShot(0, this, [this] {
            m_impl->m_pendingFlags &= static_cast<std::uint8_t>(~Impl::PendingFocus);
            Q_EMIT m_impl->m_notifier->focusChanged();
        });
    };
    auto schedulePrimary = [this] {
        if ((m_impl->m_pendingFlags & Impl::PendingPrimary) != 0) {
            return;
        }
        m_impl->m_pendingFlags |= Impl::PendingPrimary;
        QTimer::singleShot(0, this, [this] {
            m_impl->m_pendingFlags &= static_cast<std::uint8_t>(~Impl::PendingPrimary);
            Q_EMIT m_impl->m_notifier->primaryChanged();
        });
    };

    if (auto* app = qGuiApp) {
        // Hook a single screen's geometry signals to the notifier, skipping
        // if the screen is already tracked. Some Wayland platforms
        // re-announce existing screens via screenAdded() after reparenting.
        auto hookScreen = [this, scheduleScreens](QScreen* s) {
            if (!s || m_impl->hasHookedScreen(s)) {
                return;
            }
            m_impl->m_hookedScreens.append(s);
            // Drop from the list if the screen vanishes so subsequent re-adds
            // at the same address are not suppressed.
            connect(s, &QObject::destroyed, this, [this, s] {
                m_impl->removeHookedScreen(s);
            });
            connect(s, &QScreen::geometryChanged, this, scheduleScreens);
            connect(s, &QScreen::availableGeometryChanged, this, scheduleScreens);
        };

        // Forward QGuiApplication's screen-list signals onto our notifier.
        // Connection via `this` ensures auto-disconnect on destruction.
        connect(app, &QGuiApplication::screenAdded, this, [scheduleScreens, hookScreen](QScreen* s) {
            hookScreen(s);
            scheduleScreens();
        });
        connect(app, &QGuiApplication::screenRemoved, this, [this, scheduleScreens](QScreen* s) {
            // Scrub eagerly while QScreen is still valid.
            m_impl->removeHookedScreen(s);
            scheduleScreens();
        });
        connect(app, &QGuiApplication::primaryScreenChanged, this, [scheduleScreens, scheduleFocus, schedulePrimary] {
            schedulePrimary();
            scheduleScreens();
            scheduleFocus();
        });
        // Hook any already-connected screens.
        for (QScreen* s : app->screens()) {
            hookScreen(s);
        }
    } else {
        qCWarning(lcPhosphorLayer) << "DefaultScreenProvider: QGuiApplication not initialized — provider is inert";
    }
}

DefaultScreenProvider::~DefaultScreenProvider() = default;

QList<QScreen*> DefaultScreenProvider::screens() const
{
    return qGuiApp ? qGuiApp->screens() : QList<QScreen*>();
}

QScreen* DefaultScreenProvider::primary() const
{
    return qGuiApp ? qGuiApp->primaryScreen() : nullptr;
}

QScreen* DefaultScreenProvider::focused() const
{
    // Qt has no portable "focused screen" concept. Subclass and override
    // if your compositor exposes this.
    return primary();
}

ScreenProviderNotifier* DefaultScreenProvider::notifier() const
{
    return m_impl->m_notifier;
}

} // namespace PhosphorLayer
