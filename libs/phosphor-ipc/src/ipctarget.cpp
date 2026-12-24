// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcTarget.h>

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcEngine.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QJSValue>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QList>
#include <QMetaType>
#include <QQmlEngine>
#include <QVariant>
#include <QVariantMap>
#include <QtGlobal>

#include <optional>
#include <utility>

namespace PhosphorIpc {

namespace {

// An untyped QML function returns a JavaScript value, and an object or an
// array from it would otherwise go out as its toString(), "". A function
// comes back as it is, which variantToJson sends as null.
void registerJsValueConverter()
{
    registerVariantConverter(QMetaType::fromType<QJSValue>(), [](const QVariant& value) {
        return value.value<QJSValue>().toVariant(QJSValue::ConvertJSObjects);
    });
}
// When the library is loaded, so that a C++ target of a program without an
// IpcTarget has the conversion too. A linker with --as-needed drops the
// library from a program that uses no symbol of it. Such a program calls
// registerVariantConverter() itself.
Q_CONSTRUCTOR_FUNCTION(registerJsValueConverter)

std::optional<IpcLockClass> lockClassFromName(const QString& name)
{
    if (name == QLatin1String("refused")) {
        return IpcLockClass::Refused;
    }
    if (name == QLatin1String("reduced")) {
        return IpcLockClass::Reduced;
    }
    if (name == QLatin1String("allowed")) {
        return IpcLockClass::Allowed;
    }
    return std::nullopt;
}

std::optional<IpcEffect> effectFromName(const QString& name)
{
    if (name == QLatin1String("saved")) {
        return IpcEffect::Saved;
    }
    if (name == QLatin1String("temporary")) {
        return IpcEffect::Temporary;
    }
    return std::nullopt;
}

// Readers for an entry of `functions` and `events`, whose members have the
// names of the schema.

QString text(const QJsonObject& entry, const char* member)
{
    return entry.value(QLatin1String(member)).toString();
}

// A JavaScript undefined is null here.
bool isGiven(const QJsonObject& entry, const char* member)
{
    const QJsonValue value = entry.value(QLatin1String(member));
    return !value.isUndefined() && !value.isNull();
}

// The member, or undefined when it is not given or has another type, which
// warns. `owner` names the entry.
QJsonValue member(const QJsonObject& entry, const char* name, QJsonValue::Type type, const QString& owner)
{
    const QJsonValue value = entry.value(QLatin1String(name));
    if (!isGiven(entry, name) || value.type() == type) {
        return isGiven(entry, name) ? value : QJsonValue(QJsonValue::Undefined);
    }
    qWarning("PhosphorIpc::IpcTarget: '%s' of %s has the wrong type", name, qPrintable(owner));
    return QJsonValue(QJsonValue::Undefined);
}

std::optional<double> number(const QJsonObject& entry, const char* name, const QString& owner)
{
    const QJsonValue value = member(entry, name, QJsonValue::Double, owner);
    return value.isDouble() ? std::optional<double>(value.toDouble()) : std::nullopt;
}

// "'target.function(argument)'", for a warning.
QString ownerName(const QString& target, const QJsonObject& entry, const QJsonObject& part)
{
    return QStringLiteral("'%1.%2(%3)'").arg(target, text(entry, "name"), text(part, "name"));
}

QList<IpcArgumentInfo> argumentsFrom(const QString& target, const QJsonObject& entry)
{
    QList<IpcArgumentInfo> arguments;
    const QJsonArray params = entry.value(QLatin1String("params")).toArray();
    for (const QJsonValue& param : params) {
        const QJsonObject object = param.toObject();
        const QString owner = ownerName(target, entry, object);
        IpcArgumentInfo info{.name = text(object, "name"),
                             .description = text(object, "description"),
                             .type = text(object, "type"),
                             .allowedValues = member(object, "enum", QJsonValue::Array, owner).toArray(),
                             .minimum = number(object, "minimum", owner),
                             .maximum = number(object, "maximum", owner),
                             .unit = text(object, "unit")};
        if (isGiven(object, "default")) {
            info.defaultValue = object.value(QLatin1String("default"));
        }
        arguments.append(info);
    }
    return arguments;
}

IpcResultInfo resultFrom(const QString& target, const QJsonObject& entry)
{
    const QJsonObject returns = entry.value(QLatin1String("returns")).toObject();
    IpcResultInfo result{.description = text(returns, "description"), .type = text(returns, "type")};
    const QJsonArray fields = returns.value(QLatin1String("fields")).toArray();
    for (const QJsonValue& field : fields) {
        const QJsonObject object = field.toObject();
        // A mark that is not a boolean says that the author wanted one.
        const bool isPrivate = isGiven(object, "private")
            && member(object, "private", QJsonValue::Bool, ownerName(target, entry, object)).toBool(true);
        result.fields.append({.name = text(object, "name"),
                              .description = text(object, "description"),
                              .type = text(object, "type"),
                              .unit = text(object, "unit"),
                              .isPrivate = isPrivate});
    }
    return result;
}

} // namespace

IpcTarget::IpcTarget(QObject* parent)
    : QObject(parent)
{
}

IpcTarget::~IpcTarget()
{
    if (m_registered && m_router) {
        // Pass `this` so the router rejects the call when a
        // different QObject now owns the `m_target` slot. This
        // matters when an IpcTarget's registerTarget was REJECTED
        // (duplicate name): m_registered was never set true on
        // that path, so we'd skip this branch entirely; but if
        // some future path ever sets m_registered without verifying
        // ownership, the ownership check below keeps the
        // legitimate owner's binding intact.
        m_router->unregisterTarget(m_target, this);
    }
}

QString IpcTarget::target() const
{
    return m_target;
}

void IpcTarget::setTarget(const QString& name)
{
    if (m_target == name) {
        return;
    }
    // Changing target name after registration is a misuse, the
    // registry key was already published. Refuse silently with a
    // diagnostic so plugin authors notice.
    if (m_registered) {
        qWarning("PhosphorIpc::IpcTarget: target name changed after registration (was '%s', set '%s' ignored)",
                 qPrintable(m_target), qPrintable(name));
        return;
    }
    m_target = name;
    Q_EMIT targetChanged();
}

QVariantList IpcTarget::functions() const
{
    return m_functions;
}

void IpcTarget::setFunctions(const QVariantList& functions)
{
    if (m_functions == functions) {
        return;
    }
    m_functions = functions;
    if (m_registered) {
        applyFunctions();
    }
    Q_EMIT functionsChanged();
}

QVariantList IpcTarget::events() const
{
    return m_events;
}

void IpcTarget::setEvents(const QVariantList& events)
{
    if (m_events == events) {
        return;
    }
    m_events = events;
    if (m_registered) {
        applyEvents();
    }
    Q_EMIT eventsChanged();
}

void IpcTarget::applyFunctions()
{
    if (!m_router || (m_functions.isEmpty() && !m_gaveFunctions)) {
        return;
    }
    m_gaveFunctions = true;
    QList<IpcFunctionInfo> table;
    table.reserve(m_functions.size());
    for (const QVariant& value : std::as_const(m_functions)) {
        const QJsonObject entry = variantToJson(value).toObject();
        IpcFunctionInfo info{.name = text(entry, "name")};
        info.timeoutMs = entry.value(QLatin1String("timeoutMs")).toVariant().toInt();
        info.description = text(entry, "description");
        info.arguments = argumentsFrom(m_target, entry);
        info.result = resultFrom(m_target, entry);
        const QJsonArray errors = entry.value(QLatin1String("errors")).toArray();
        for (const QJsonValue& error : errors) {
            const QJsonObject object = error.toObject();
            info.errors.append({.code = text(object, "code"), .description = text(object, "description")});
        }
        const auto warn = [&](const char* member, const char* names) {
            qWarning("PhosphorIpc::IpcTarget '%s': '%s' is not a value of %s (%s) for '%s'", qPrintable(m_target),
                     qPrintable(entry.value(QLatin1String(member)).toVariant().toString()), member, names,
                     qPrintable(info.name));
        };
        if (isGiven(entry, "lockClass")) {
            info.lockClass = lockClassFromName(text(entry, "lockClass"));
            if (!info.lockClass) {
                warn("lockClass", "refused, reduced, allowed");
            }
        }
        if (isGiven(entry, "effect")) {
            info.effect = effectFromName(text(entry, "effect"));
            if (!info.effect) {
                warn("effect", "saved, temporary");
            }
        }
        table.append(info);
    }
    // With this object: the router can have given the name to another
    // target since, and then ignores the table.
    m_router->setFunctionInfo(m_target, table, this);
}

void IpcTarget::applyEvents()
{
    if (!m_router || (m_events.isEmpty() && !m_gaveEvents)) {
        return;
    }
    m_gaveEvents = true;
    QList<IpcEventInfo> table;
    table.reserve(m_events.size());
    for (const QVariant& value : std::as_const(m_events)) {
        const QJsonObject entry = variantToJson(value).toObject();
        table.append({.name = text(entry, "name"),
                      .description = text(entry, "description"),
                      .arguments = argumentsFrom(m_target, entry),
                      .query = text(entry, "query")});
    }
    m_router->setEventInfo(m_target, table, this);
}

bool IpcTarget::isReduced() const
{
    return IpcCallContext::isReduced();
}

void IpcTarget::sendErrorReply(const QString& message)
{
    IpcCallContext::sendErrorReply(message);
}

void IpcTarget::sendError(const QString& code, const QString& message, const QVariantMap& detail)
{
    IpcCallContext::sendErrorReply(code, message, variantToJson(detail).toObject());
}

void IpcTarget::classBegin()
{
    // No-op: registration happens in componentComplete, after QML
    // has finished setting the target property.
}

void IpcTarget::emitEvent(const QString& signalName, const QVariantList& args)
{
    if (!m_router || !m_registered) {
        qWarning(
            "PhosphorIpc::IpcTarget::emitEvent: target '%s' is not registered (router missing or registration "
            "rejected)",
            qPrintable(m_target));
        return;
    }
    if (signalName.isEmpty()) {
        qWarning("PhosphorIpc::IpcTarget::emitEvent: empty signalName ignored");
        return;
    }
    // Walk args through the shared variantToJson so subscription
    // payloads match the JSON shape sync calls emit for return
    // values. (QJsonArray::fromVariantList would drop unknown
    // metatypes to null where the call path drops them to
    // toString, keeping a single converter is the only way to
    // avoid drift.)
    QJsonArray jsonArgs;
    for (const QVariant& v : args) {
        jsonArgs.append(variantToJson(v));
    }
    m_router->broadcastEvent(m_target, signalName, jsonArgs);
}

void IpcTarget::componentComplete()
{
    if (m_target.isEmpty()) {
        qWarning("PhosphorIpc::IpcTarget: missing 'target' property, not registered");
        return;
    }
    QQmlEngine* engine = qmlEngine(this);
    if (!engine) {
        qWarning("PhosphorIpc::IpcTarget '%s': no QQmlEngine (instantiated outside QML?)", qPrintable(m_target));
        return;
    }
    IpcRouter* router = IpcEngine::routerFor(engine);
    if (!router) {
        qWarning("PhosphorIpc::IpcTarget '%s': no router installed on the engine via IpcEngine::install()",
                 qPrintable(m_target));
        return;
    }
    m_router = router;
    // registerTarget returns false when the registry already binds
    // `m_target` to a different object (first-registration-wins).
    // Only flip m_registered on success so the destructor's
    // unregisterTarget call doesn't tear down the legitimate
    // owner's binding when this IpcTarget is destroyed. emitEvent
    // also checks m_registered before broadcasting so duplicate-
    // rejected targets can't fire events under the wire-name that
    // a different object owns.
    if (!router->registerTarget(m_target, this)) {
        m_router.clear();
        return;
    }
    m_registered = true;
    applyFunctions();
    applyEvents();
}

} // namespace PhosphorIpc
