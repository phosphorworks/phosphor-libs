// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcompositor_export.h"

#include <QLatin1String>
#include <QMetaType>
#include <QString>
#include <QVariant>
#include <QVariantList>

#include <functional>
#include <utility>

#ifdef QT_DBUS_LIB
#include <QDBusArgument>
#include <QDBusVariant>
#endif

class QObject;

namespace PhosphorCompositor {

/// Flat value reply returned by IPlacementTransport::callAsync().
/// Carries positional return arguments as plain QVariants without exposing
/// D-Bus watcher or message types to callers.
struct TransportReply
{
    bool ok = false;
    QVariantList values;
    QString errorName;
    QString errorMessage;

    [[nodiscard]] bool isUnknownMethod() const noexcept
    {
        return !ok && errorName == QLatin1String("org.freedesktop.DBus.Error.UnknownMethod");
    }

    [[nodiscard]] int count() const noexcept
    {
        return static_cast<int>(values.size());
    }

    [[nodiscard]] QVariant unwrappedAt(int index) const
    {
        if (index < 0 || index >= values.size()) {
            return {};
        }
        const QVariant& raw = values.at(index);
#ifdef QT_DBUS_LIB
        if (raw.userType() == qMetaTypeId<QDBusVariant>()) {
            return raw.value<QDBusVariant>().variant();
        }
#endif
        return raw;
    }

    template<typename T>
    [[nodiscard]] T argAt(int index, T fallback = {}) const
    {
        if (index < 0 || index >= values.size()) {
            return fallback;
        }
        QVariant val = unwrappedAt(index);
#ifdef QT_DBUS_LIB
        if (val.userType() == qMetaTypeId<QDBusArgument>()) {
            return qdbus_cast<T>(val);
        }
#endif
        if (!val.isValid()) {
            return fallback;
        }
        const QMetaType targetType = QMetaType::fromType<T>();
        if (val.metaType() != targetType && !val.convert(targetType)) {
            return fallback;
        }
        return val.value<T>();
    }
};

/// Abstract asynchronous transport between a compositor host and the placement
/// engine runtime.
///
/// Out-of-process compositor plugins use DBusPlacementTransport over the
/// session D-Bus (all calls asynchronous, never using synchronous
/// QDBusInterface). An in-process compositor implements the same boundary
/// directly against the engine runtime's services.
///
/// Ordering contract (critical for shared handler state machines):
///   - Signals emitted by the runtime during a call (for example beginDrag or
///     endDrag) MUST be delivered before that call's ReplyCallback runs.
///   - ReplyCallback MUST always run asynchronously (queued on the event loop),
///     never synchronously inside callAsync(), so callers are never re-entered
///     mid-call.
///   - If @p context is non-null and destroyed before the reply arrives,
///     @p onReply MUST NOT be invoked.
class PHOSPHORCOMPOSITOR_EXPORT IPlacementTransport
{
public:
    IPlacementTransport() = default;
    virtual ~IPlacementTransport() = default;

    IPlacementTransport(const IPlacementTransport&) = delete;
    IPlacementTransport& operator=(const IPlacementTransport&) = delete;
    IPlacementTransport(IPlacementTransport&&) = delete;
    IPlacementTransport& operator=(IPlacementTransport&&) = delete;

    using ReplyCallback = std::function<void(const TransportReply&)>;

    /// Send an asynchronous call and invoke @p onReply when it completes.
    /// @p timeoutMs < 0 uses the transport's default timeout.
    virtual void callAsync(QObject* context, const QString& interface, const QString& method, const QVariantList& args,
                           ReplyCallback onReply, int timeoutMs = -1) = 0;

    /// Read a property on @p interface asynchronously.
    /// The default implementation forwards through org.freedesktop.DBus.Properties.Get
    /// and marks an empty reply as failed so single-value callers can rely on reply.ok.
    virtual void getPropertyAsync(QObject* context, const QString& interface, const QString& property,
                                  ReplyCallback onReply, int timeoutMs = -1)
    {
        callAsync(
            context, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"), {interface, property},
            [onReply = std::move(onReply)](const TransportReply& reply) {
                if (!onReply) {
                    return;
                }
                if (reply.ok && reply.count() < 1) {
                    TransportReply emptyErr;
                    emptyErr.ok = false;
                    emptyErr.errorMessage = QStringLiteral("Empty property reply");
                    onReply(emptyErr);
                    return;
                }
                onReply(reply);
            },
            timeoutMs);
    }

    /// Send an asynchronous call whose reply is discarded, logging any transport
    /// failure under @p logContext.
    virtual void callFireAndForget(QObject* context, const QString& interface, const QString& method,
                                   const QVariantList& args, const QString& logContext = {}) = 0;

    /// Send a one-way notification expecting no reply.
    virtual void sendOneWay(const QString& interface, const QString& method, const QVariantList& args = {}) = 0;

    /// Subscribe @p receiver/@p slot to a runtime signal on @p interface.
    virtual bool connectSignal(const QString& interface, const QString& signalName, QObject* receiver,
                               const char* slot) = 0;

    /// Unsubscribe @p receiver/@p slot from a runtime signal on @p interface.
    virtual void disconnectSignal(const QString& interface, const QString& signalName, QObject* receiver,
                                  const char* slot) = 0;

    /// Convenience wrapper for loading a single setting via Settings.getSetting.
    virtual void loadSettingAsync(QObject* context, const QString& name,
                                  std::function<void(const QVariant&)> onValue) = 0;
};

} // namespace PhosphorCompositor
