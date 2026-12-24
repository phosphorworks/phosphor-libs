// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/phosphoripc_export.h>

#include <QObject>
#include <QPointer>
#include <QQmlParserStatus>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtCore/qtclasshelpermacros.h>
#include <QtQml/qqmlregistration.h>

namespace PhosphorIpc {

// Pointer-only member; full definition only needed in the .cpp.
class IpcRouter;

// QML-side declarative wrapper for IpcRouter target registration.
// Instantiated by user QML; auto-registers with the application's
// IpcRouter in componentComplete(). Functions and signals declared
// on the IpcTarget item itself form the exposed surface, the
// schema generator walks the IpcTarget's own metaobject.
//
// Router discovery: looks for the QQmlEngine property
// "phosphorIpcRouter" stashed by IpcEngine::install(). If the
// application forgot to install the router, the IpcTarget logs a
// qWarning at componentComplete and stays inert (no registration);
// the rest of the QML tree continues to work.
//
// Lifetime: the router's QHash<QString, QPointer<QObject>> entry
// auto-clears when this QObject is destroyed, but IpcTarget also
// explicitly unregisters in its destructor so the registry's
// targetUnregistered signal fires. The destructor passes `this` to
// `unregisterTarget(name, obj)` so the router can reject the call
// if the registration was rejected (duplicate name) and a different
// target now owns the registry slot. Without that ownership check
// a duplicate-rejected IpcTarget would tear down the legitimate
// owner's binding on destruction.
class PHOSPHORIPC_EXPORT IpcTarget : public QObject, public QQmlParserStatus, protected IpcCallContext
{
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    QML_ELEMENT
    // The methods of this class and of its bases are not on the wire. The
    // router and the schema generator, which do not know this class, read
    // the mark (detail::firstUserMethodIndex in ipcrouterdetail.h).
    Q_CLASSINFO("PhosphorIpc.Wrapper", "true")
    Q_PROPERTY(QString target READ target WRITE setTarget NOTIFY targetChanged)
    // The function table of the target, as IpcRouter::setFunctionInfo takes
    // it from a C++ target. Each entry is an object:
    //
    //     functions: [
    //         { name: "status", lockClass: "reduced" },
    //         { name: "scan", lockClass: "refused", timeoutMs: 10000 },
    //     ]
    //
    // When C++ gave a table for the name, without an object, that one stays,
    // and the router ignores this property with a warning.
    //
    // `lockClass` is "refused", "reduced" or "allowed". Without it, or with
    // another value (which warns), the function has no class. `timeoutMs`
    // is optional.
    Q_PROPERTY(QVariantList functions READ functions WRITE setFunctions NOTIFY functionsChanged)
public:
    explicit IpcTarget(QObject* parent = nullptr);
    ~IpcTarget() override;
    Q_DISABLE_COPY_MOVE(IpcTarget)

    [[nodiscard]] QString target() const;
    void setTarget(const QString& name);

    [[nodiscard]] QVariantList functions() const;
    void setFunctions(const QVariantList& functions);

    // Push an event to every subscriber for (target, signalName).
    // QML plugin authors call this whenever a wire-visible state
    // transition happens, explicit per-transition, in contrast
    // to an auto-introspected Qt-signal hook. The args list is
    // serialized to JSON via the router's variant-to-JSON helper
    // (the same one used for sync call return values), so any
    // QVariantList-shaped payload works.
    //
    // The access check does not cover events. Leave private content out of
    // `args` while the session is locked, and send the state again after the
    // unlock. Take the lock state from the application: isReduced() is false
    // outside a call.
    Q_INVOKABLE void emitEvent(const QString& signalName, const QVariantList& args = {});

    // Fails the wire call that runs the QML function, as
    // IpcCallContext::sendErrorReply does for a C++ target. The client
    // gets a CALL_FAILED error with `message`, and the function's
    // return value is dropped. Outside a wire call it does nothing.
    // IpcTarget's own methods are not callable over the wire.
    Q_INVOKABLE void sendErrorReply(const QString& message);

    // sendErrorReply() with a code and a detail object, as the overload of
    // IpcCallContext does for a C++ target:
    //     sendError("NO_WINDOW", "no window " + id, { windowId: id })
    // An empty code sends CALL_FAILED.
    Q_INVOKABLE void sendError(const QString& code, const QString& message, const QVariantMap& detail = {});

    // True when the access check of the application reduces the wire call
    // that runs the QML function (IpcCallContext::isReduced). A function of
    // the class "reduced" asks one time, before it builds its answer or sends
    // an error. Without that question, the client gets SESSION_LOCKED.
    Q_INVOKABLE bool isReduced() const;

    // QQmlParserStatus, register with the router after QML has
    // finished setting up the item (so the `target` property is
    // populated).
    void classBegin() override;
    void componentComplete() override;

Q_SIGNALS:
    void targetChanged();
    void functionsChanged();

private:
    // Gives the router the table of `functions`.
    void applyFunctions();
    // Whether the item gave the router a table.
    bool m_gaveFunctions = false;

    QString m_target;
    QVariantList m_functions;
    QPointer<IpcRouter> m_router;
    bool m_registered = false;
};

} // namespace PhosphorIpc
