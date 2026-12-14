// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <PhosphorCompositor/IPlacementTransport.h>

#include <QPointer>

namespace PhosphorCompositor {

/// Session-bus D-Bus implementation of IPlacementTransport for out-of-process
/// compositor hosts.
/// Uses QDBusMessage::createMethodCall and QDBusConnection::asyncCall
/// exclusively (never synchronous QDBusInterface introspection on the
/// compositor thread).
class PHOSPHORCOMPOSITOR_EXPORT DBusPlacementTransport final : public IPlacementTransport
{
public:
    explicit DBusPlacementTransport(QObject* owner = nullptr);
    ~DBusPlacementTransport() override = default;

    void callAsync(QObject* context, const QString& interface, const QString& method, const QVariantList& args,
                   ReplyCallback onReply, int timeoutMs = -1) override;

    void callFireAndForget(QObject* context, const QString& interface, const QString& method, const QVariantList& args,
                           const QString& logContext = {}) override;

    void sendOneWay(const QString& interface, const QString& method, const QVariantList& args = {}) override;

    bool connectSignal(const QString& interface, const QString& signalName, QObject* receiver,
                       const char* slot) override;

    void disconnectSignal(const QString& interface, const QString& signalName, QObject* receiver,
                          const char* slot) override;

    void loadSettingAsync(QObject* context, const QString& name, std::function<void(const QVariant&)> onValue) override;

private:
    QPointer<QObject> m_owner;
    bool m_hasOwner = false;
};

} // namespace PhosphorCompositor
