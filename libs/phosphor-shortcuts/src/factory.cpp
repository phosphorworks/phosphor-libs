// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorShortcuts/Factory.h"

#include "PhosphorShortcuts/IBackend.h"
#include "backends.h"
#include "shortcutslogging.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>

namespace PhosphorShortcuts {

namespace {

#ifdef PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL
const QString kKGlobalAccelService = QStringLiteral("org.kde.kglobalaccel");
#endif
const QString kPortalService = QStringLiteral("org.freedesktop.portal.Desktop");

std::unique_ptr<IBackend> autoSelect(QObject* parent)
{
    auto* bus = QDBusConnection::sessionBus().interface();
    if (!bus) {
        qCInfo(lcPhosphorShortcuts) << "No D-Bus session bus is available. No shortcut backend selected.";
        return nullptr;
    }

#ifdef PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL
    if (bus->isServiceRegistered(kKGlobalAccelService)) {
        qCInfo(lcPhosphorShortcuts) << "Selected backend: KGlobalAccel";
        return std::make_unique<KGlobalAccelBackend>(parent);
    }
#endif

    // Trust isServiceRegistered. Constructing a QDBusInterface here issues a
    // synchronous Introspect call, which stalls startup by a D-Bus round-trip
    // when the portal is slow. If the service is registered without the
    // GlobalShortcuts interface, PortalBackend detects that in its
    // CreateSession reply and latches m_sessionFailed, so ready() still fires.
    if (bus->isServiceRegistered(kPortalService)) {
        qCInfo(lcPhosphorShortcuts) << "Selected backend: Portal";
        return std::make_unique<PortalBackend>(parent);
    }

#ifdef PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL
    qCInfo(lcPhosphorShortcuts) << "Neither KGlobalAccel nor the XDG Desktop Portal is registered on the session bus."
                                << "No shortcut backend selected.";
#else
    qCInfo(lcPhosphorShortcuts) << "The XDG Desktop Portal is not registered on the session bus."
                                << "No shortcut backend selected.";
#endif
    return nullptr;
}

} // namespace

std::unique_ptr<IBackend> createBackend(BackendHint hint, QObject* parent)
{
    switch (hint) {
    case BackendHint::Auto:
        return autoSelect(parent);
    case BackendHint::KGlobalAccel:
#ifdef PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL
        return std::make_unique<KGlobalAccelBackend>(parent);
#else
        qCWarning(lcPhosphorShortcuts)
            << "KGlobalAccel backend requested, but phosphor-shortcuts was built without KF6::GlobalAccel."
            << "Returning nullptr.";
        return nullptr;
#endif
    case BackendHint::Portal:
        return std::make_unique<PortalBackend>(parent);
    case BackendHint::Native:
        // Native is reserved for a future compositor grabber. Return nullptr
        // instead of substituting another backend so misconfiguration is
        // visible.
        qCCritical(lcPhosphorShortcuts)
            << "Native backend is not implemented yet. createBackend(BackendHint::Native) returns nullptr."
            << "Pass BackendHint::Auto for automatic selection.";
        return nullptr;
    }
    // Adding a new BackendHint without a case above fails to compile under
    // -Wswitch and -Wswitch-enum. Guard invalid enum values at run time.
    Q_ASSERT_X(false, "PhosphorShortcuts::createBackend", "Unknown BackendHint");
    qCWarning(lcPhosphorShortcuts) << "Unknown BackendHint value" << static_cast<int>(hint)
                                   << "passed to createBackend(). Returning nullptr.";
    return nullptr;
}

} // namespace PhosphorShortcuts
