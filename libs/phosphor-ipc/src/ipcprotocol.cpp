// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcProtocol.h>

#include "ipcrouterdetail.h"

#include <QCborValue>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLatin1String>
#include <QMetaType>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QVariantHash>
#include <QVariantList>
#include <QVariantMap>
#include <QWriteLocker>

#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace PhosphorIpc {

std::optional<qint64> integerId(const QJsonValue& value)
{
    if (!value.isDouble()) {
        return std::nullopt;
    }
    // 2^53: up to it a double holds every integer, so a reader that keeps
    // JSON numbers as doubles has the same id as one that keeps integers.
    constexpr qint64 MaxExactInteger = qint64(1) << 53;
    // QJsonValue keeps a number written as an integer exactly, where
    // toDouble() would round one above 2^53 to a neighbor inside the test
    // below.
    const QCborValue number = QCborValue::fromJsonValue(value);
    if (number.isInteger()) {
        const qint64 integer = number.toInteger();
        if (integer < -MaxExactInteger || integer > MaxExactInteger) {
            return std::nullopt;
        }
        return integer;
    }
    // A number written with a fraction or an exponent, such as 5.0 or 1e2.
    const double d = value.toDouble();
    if (!std::isfinite(d) || std::trunc(d) != d || std::fabs(d) > static_cast<double>(MaxExactInteger)) {
        return std::nullopt;
    }
    return static_cast<qint64>(d);
}

std::optional<Request> parseRequest(const QByteArray& line, QString* parseError, qint64* requestId)
{
    if (requestId) {
        *requestId = 0;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError) {
        if (parseError) {
            *parseError = QStringLiteral("malformed JSON at offset %1: %2").arg(err.offset).arg(err.errorString());
        }
        return std::nullopt;
    }
    if (!doc.isObject()) {
        if (parseError) {
            *parseError = QStringLiteral("request root is not a JSON object");
        }
        return std::nullopt;
    }
    const QJsonObject obj = doc.object();

    Request req;
    // `id` correlates request to response. Absent or null gives 0: a
    // client that needs no correlation can leave it out, as a one-shot
    // CLI call does. An id of another type is a malformed request, not a
    // silent fallback to 0. Otherwise a client that sends a wrong id type
    // gets error frames without an id, since 0 is the "no id" value of
    // buildError.
    const QJsonValue idValue = obj.value(QLatin1String(Field::Id));
    if (idValue.isDouble()) {
        const auto parsed = integerId(idValue);
        if (!parsed) {
            if (parseError) {
                *parseError = QStringLiteral("'id' must be an integer from -2^53 to 2^53");
            }
            return std::nullopt;
        }
        req.id = *parsed;
        if (requestId) {
            *requestId = req.id;
        }
    } else if (!idValue.isUndefined() && !idValue.isNull()) {
        if (parseError) {
            *parseError = QStringLiteral("'id' must be a number if present");
        }
        return std::nullopt;
    }
    // After the id, so that the error for a line without a type can name
    // the request.
    req.type = obj.value(QLatin1String(Field::Type)).toString();
    if (req.type.isEmpty()) {
        if (parseError) {
            *parseError = QStringLiteral("missing or non-string 'type' field");
        }
        return std::nullopt;
    }
    req.target = obj.value(QLatin1String(Field::Target)).toString();
    req.fn = obj.value(QLatin1String(Field::Fn)).toString();
    req.signalName = obj.value(QLatin1String(Field::Signal)).toString();
    const QJsonValue subIdValue = obj.value(QLatin1String(Field::SubscriptionId));
    if (subIdValue.isDouble()) {
        const auto parsed = integerId(subIdValue);
        if (!parsed) {
            if (parseError) {
                *parseError = QStringLiteral("'subscriptionId' must be an integer from -2^53 to 2^53");
            }
            return std::nullopt;
        }
        req.subscriptionId = *parsed;
    } else if (!subIdValue.isUndefined() && !subIdValue.isNull()) {
        if (parseError) {
            *parseError = QStringLiteral("'subscriptionId' must be a number if present");
        }
        return std::nullopt;
    }
    if (req.type == QLatin1String(RequestType::Call)) {
        const QJsonValue noReply = obj.value(QLatin1String(Field::NoReply));
        if (!noReply.isBool() && !noReply.isUndefined() && !noReply.isNull()) {
            if (parseError) {
                *parseError = QStringLiteral("'noReply' must be a boolean if present");
            }
            return std::nullopt;
        }
        req.noReply = noReply.toBool();
    }
    // Per-type required-field validation. The router's dispatchers
    // would reject most of these with the correct error code at
    // runtime, but validating at parse-time surfaces them as
    // MALFORMED_REQUEST (the accurate shape) instead of e.g.
    // NO_SUCH_TARGET for an empty target string.
    if ((req.type == QLatin1String(RequestType::Call) || req.type == QLatin1String(RequestType::Schema)
         || req.type == QLatin1String(RequestType::Subscribe))
        && req.target.isEmpty()) {
        if (parseError) {
            *parseError = QStringLiteral("'%1' requires a non-empty 'target'").arg(req.type);
        }
        return std::nullopt;
    }
    if (req.type == QLatin1String(RequestType::Call) && req.fn.isEmpty()) {
        if (parseError) {
            *parseError = QStringLiteral("'call' requires a non-empty 'fn'");
        }
        return std::nullopt;
    }
    if (req.type == QLatin1String(RequestType::Subscribe) && req.signalName.isEmpty()) {
        if (parseError) {
            *parseError = QStringLiteral("'subscribe' requires a non-empty 'signal'");
        }
        return std::nullopt;
    }
    // The call that the arguments belong to: the request, or the query of a
    // subscribe.
    QJsonObject call = obj;
    if (req.type == QLatin1String(RequestType::Subscribe)) {
        const QJsonValue query = obj.value(QLatin1String(Field::Query));
        call = query.toObject();
        req.fn = call.value(QLatin1String(Field::Fn)).toString();
        if (!query.isUndefined() && !query.isNull() && req.fn.isEmpty()) {
            if (parseError) {
                *parseError = QStringLiteral("'query' must be an object with a non-empty 'fn' if present");
            }
            return std::nullopt;
        }
    }
    // Unsubscribe requires a non-zero `subscriptionId`. id=0 is the
    // protocol's "absent" sentinel; without this check an unsubscribe
    // with a missing field would parse successfully and reach the
    // dispatcher, which would then report NO_SUCH_SUBSCRIPTION for
    // "unknown subscriptionId 0" — accurate but the actual fault is
    // a malformed request.
    if (req.type == QLatin1String(RequestType::Unsubscribe) && req.subscriptionId == 0) {
        if (parseError) {
            *parseError = QStringLiteral("'unsubscribe' requires a non-zero 'subscriptionId'");
        }
        return std::nullopt;
    }
    // Args are absent or null (a call without arguments) or an array.
    // Any other value is a malformed request. The cap spares the router
    // the QVariantList of an array that no method could take.
    const QJsonValue argsValue = call.value(QLatin1String(Field::Args));
    if (argsValue.isArray()) {
        const QJsonArray argsArray = argsValue.toArray();
        if (argsArray.size() > MaxRequestArgs) {
            if (parseError) {
                *parseError =
                    QStringLiteral("'args' length %1 exceeds limit of %2").arg(argsArray.size()).arg(MaxRequestArgs);
            }
            return std::nullopt;
        }
        req.args = argsArray.toVariantList();
    } else if (!argsValue.isUndefined() && !argsValue.isNull()) {
        if (parseError) {
            *parseError = QStringLiteral("'args' must be an array if present");
        }
        return std::nullopt;
    }
    return req;
}

QJsonObject buildReply(qint64 id, const QJsonValue& result)
{
    QJsonObject obj;
    obj.insert(QLatin1String(Field::Type), QLatin1String(ResponseType::Reply));
    obj.insert(QLatin1String(Field::Id), static_cast<double>(id));
    // QJsonObject::insert drops the key for an undefined value, and a
    // reply always carries `result`.
    obj.insert(QLatin1String(Field::Result), result.isUndefined() ? QJsonValue(QJsonValue::Null) : result);
    return obj;
}

QJsonObject buildEvent(qint64 subscriptionId, const QJsonValue& args)
{
    QJsonObject obj;
    obj.insert(QLatin1String(Field::Type), QLatin1String(ResponseType::Event));
    obj.insert(QLatin1String(Field::SubscriptionId), static_cast<double>(subscriptionId));
    obj.insert(QLatin1String(Field::Args), args);
    return obj;
}

QJsonObject buildEvent(const QString& target, const QString& signalName, const QJsonValue& args)
{
    QJsonObject obj;
    obj.insert(QLatin1String(Field::Type), QLatin1String(ResponseType::Event));
    obj.insert(QLatin1String(Field::Target), target);
    obj.insert(QLatin1String(Field::Signal), signalName);
    obj.insert(QLatin1String(Field::Args), args);
    return obj;
}

QJsonObject buildError(qint64 id, const QString& code, const QString& message, const QJsonObject& detail)
{
    QJsonObject obj;
    obj.insert(QLatin1String(Field::Type), QLatin1String(ResponseType::Error));
    if (id != 0) {
        obj.insert(QLatin1String(Field::Id), static_cast<double>(id));
    }
    obj.insert(QLatin1String(Field::Code), code);
    obj.insert(QLatin1String(Field::Message), message);
    if (!detail.isEmpty()) {
        obj.insert(QLatin1String(Field::Detail), detail);
    }
    return obj;
}

namespace {

// The converters of registerVariantConverter, by type id. A library
// registers its own when it is loaded, on any thread.
class VariantConverters
{
public:
    void insert(int typeId, VariantConverter converter)
    {
        const QWriteLocker locker(&m_lock);
        m_converters.insert(typeId, converter);
    }
    VariantConverter find(int typeId) const
    {
        const QReadLocker locker(&m_lock);
        return m_converters.value(typeId, nullptr);
    }

private:
    mutable QReadWriteLock m_lock;
    QHash<int, VariantConverter> m_converters;
};

VariantConverters& variantConverters()
{
    static VariantConverters converters;
    return converters;
}

// How deep a conversion is in lists, maps and converters. The first value
// that is too deep ends the whole conversion, so that a list that contains
// itself two times does not double the work with each level.
class Nesting
{
public:
    // Whether the conversion goes on one level down. leave() ends the level.
    [[nodiscard]] bool enter()
    {
        if (m_depth == MaxVariantNesting) {
            m_tooDeep = true;
        }
        if (m_tooDeep) {
            return false;
        }
        ++m_depth;
        return true;
    }
    void leave()
    {
        --m_depth;
    }
    [[nodiscard]] bool isTooDeep() const
    {
        return m_tooDeep;
    }

private:
    int m_depth = 0;
    bool m_tooDeep = false;
};

QJsonValue toJson(const QVariant& v, Nesting& nesting);

QJsonValue listToJson(const QVariantList& list, Nesting& nesting)
{
    if (!nesting.enter()) {
        return QJsonValue::Null;
    }
    QJsonArray array;
    for (const QVariant& item : list) {
        array.append(toJson(item, nesting));
        if (nesting.isTooDeep()) {
            break;
        }
    }
    nesting.leave();
    return array;
}

// `map` is a QVariantMap or a QVariantHash. The iterators are constant, so
// that the shared map does not detach on each event of the hot path.
template<typename Map>
QJsonValue mapToJson(const Map& map, Nesting& nesting)
{
    if (!nesting.enter()) {
        return QJsonValue::Null;
    }
    QJsonObject object;
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        object.insert(it.key(), toJson(it.value(), nesting));
        if (nesting.isTooDeep()) {
            break;
        }
    }
    nesting.leave();
    return object;
}

// The converted form of `value`, or nothing when it holds no value that a
// converter changes. So a container without one is not copied.
std::optional<QVariant> toNative(const QVariant& value, Nesting& nesting);

// The same for a QVariantMap or a QVariantHash.
template<typename Map>
std::optional<QVariant> mapToNative(const Map& map, Nesting& nesting)
{
    std::optional<Map> changed;
    for (auto it = map.cbegin(); it != map.cend() && !nesting.isTooDeep(); ++it) {
        if (std::optional<QVariant> entry = toNative(it.value(), nesting)) {
            if (!changed) {
                changed = map;
            }
            changed->insert(it.key(), *std::move(entry));
        }
    }
    return changed ? std::optional<QVariant>(QVariant(*changed)) : std::nullopt;
}

std::optional<QVariant> listToNative(const QVariantList& list, Nesting& nesting)
{
    std::optional<QVariantList> changed;
    for (qsizetype i = 0; i < list.size() && !nesting.isTooDeep(); ++i) {
        if (std::optional<QVariant> entry = toNative(list.at(i), nesting)) {
            if (!changed) {
                changed = list;
            }
            changed->replace(i, *std::move(entry));
        }
    }
    return changed ? std::optional<QVariant>(QVariant(*changed)) : std::nullopt;
}

std::optional<QVariant> toNative(const QVariant& value, Nesting& nesting)
{
    const int type = value.typeId();
    const VariantConverter converter = type >= QMetaType::User ? variantConverters().find(type) : nullptr;
    const bool isContainer =
        type == QMetaType::QVariantList || type == QMetaType::QVariantMap || type == QMetaType::QVariantHash;
    if ((!converter && !isContainer) || !nesting.enter()) {
        return std::nullopt;
    }
    std::optional<QVariant> native;
    if (converter) {
        const QVariant converted = converter(value);
        native = converted;
        // As in toJson: the value has no other form.
        if (converted.metaType() != value.metaType()) {
            if (std::optional<QVariant> inner = toNative(converted, nesting)) {
                native = std::move(inner);
            }
        }
    } else if (type == QMetaType::QVariantList) {
        native = listToNative(*static_cast<const QVariantList*>(value.constData()), nesting);
    } else if (type == QMetaType::QVariantMap) {
        native = mapToNative(*static_cast<const QVariantMap*>(value.constData()), nesting);
    } else {
        native = mapToNative(*static_cast<const QVariantHash*>(value.constData()), nesting);
    }
    nesting.leave();
    return native;
}

} // namespace

void registerVariantConverter(QMetaType type, VariantConverter converter)
{
    variantConverters().insert(type.id(), converter);
}

QString bytesToJson(const QByteArray& bytes)
{
    return QString::fromLatin1(bytes.toBase64());
}

std::optional<QByteArray> bytesFromJson(const QJsonValue& value)
{
    if (!value.isString()) {
        return std::nullopt;
    }
    // A character outside Latin-1 becomes one that base64 does not have.
    const QByteArray encoded = value.toString().toLatin1();
    // Qt takes a string without its padding, and so one that was cut.
    if (encoded.size() % 4 != 0) {
        return std::nullopt;
    }
    QByteArray::FromBase64Result decoded =
        QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        return std::nullopt;
    }
    return *std::move(decoded);
}

QByteArray writeLine(const QJsonObject& obj)
{
    QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    return bytes;
}

QVariant detail::convertRegistered(const QVariant& value, bool* tooDeep)
{
    Nesting nesting;
    const std::optional<QVariant> native = toNative(value, nesting);
    *tooDeep = nesting.isTooDeep();
    return *tooDeep ? QVariant() : native.value_or(value);
}

QJsonValue detail::variantToJson(const QVariant& value, bool* tooDeep)
{
    Nesting nesting;
    const QJsonValue json = toJson(value, nesting);
    *tooDeep = nesting.isTooDeep();
    return *tooDeep ? QJsonValue(QJsonValue::Null) : json;
}

QJsonValue variantToJson(const QVariant& v)
{
    bool tooDeep = false;
    const QJsonValue json = detail::variantToJson(v, &tooDeep);
    if (tooDeep) {
        qWarning(
            "PhosphorIpc::variantToJson: a value of the type %s has more than %d levels or contains itself, and "
            "becomes null",
            v.typeName(), MaxVariantNesting);
    }
    return json;
}

namespace {

// QJsonValue holds a qint64 exactly, and nothing larger but as a double.
QJsonValue unsignedToJson(qulonglong number)
{
    return number <= qulonglong(std::numeric_limits<qint64>::max()) ? QJsonValue(static_cast<qint64>(number))
                                                                    : QJsonValue(static_cast<double>(number));
}

QJsonValue toJson(const QVariant& v, Nesting& nesting)
{
    if (!v.isValid()) {
        return QJsonValue::Null;
    }
    if (v.typeId() >= QMetaType::User) {
        if (const VariantConverter converter = variantConverters().find(v.typeId())) {
            const QVariant converted = converter(v);
            // JSON has no form for the value, and converting it again
            // would never end.
            if (converted.metaType() == v.metaType()) {
                return QJsonValue::Null;
            }
            if (!nesting.enter()) {
                return QJsonValue::Null;
            }
            const QJsonValue json = toJson(converted, nesting);
            nesting.leave();
            return json;
        }
    }
    const void* raw = v.constData();
    switch (v.typeId()) {
    case QMetaType::Nullptr:
        // A JSON null that came in as an argument, or a JavaScript null.
        return QJsonValue::Null;
    case QMetaType::Bool:
        return raw ? *static_cast<const bool*>(raw) : v.toBool();
    case QMetaType::Int:
        return static_cast<double>(raw ? *static_cast<const int*>(raw) : v.toInt());
    case QMetaType::LongLong:
        return QJsonValue(raw ? *static_cast<const qlonglong*>(raw) : v.toLongLong());
    case QMetaType::Short:
    case QMetaType::Long:
    case QMetaType::SChar:
    case QMetaType::Char:
        return QJsonValue(v.toLongLong());
    case QMetaType::UInt:
        return static_cast<double>(raw ? *static_cast<const uint*>(raw) : v.toUInt());
    case QMetaType::ULongLong:
        return unsignedToJson(raw ? *static_cast<const qulonglong*>(raw) : v.toULongLong());
    case QMetaType::UShort:
    case QMetaType::ULong:
    case QMetaType::UChar:
        return unsignedToJson(v.toULongLong());
    case QMetaType::Double:
        return raw ? *static_cast<const double*>(raw) : v.toDouble();
    case QMetaType::Float:
    case QMetaType::Float16:
        return v.toDouble();
    case QMetaType::QString:
        return raw ? QJsonValue(*static_cast<const QString*>(raw)) : QJsonValue(v.toString());
    case QMetaType::QDateTime: {
        // QVariant::toString() gives local time with no offset, which a
        // reader in another time zone cannot place.
        if (raw) {
            const auto& dateTime = *static_cast<const QDateTime*>(raw);
            return dateTime.isValid() ? QJsonValue(dateTime.toUTC().toString(Qt::ISODateWithMs))
                                      : QJsonValue(QJsonValue::Null);
        }
        const QDateTime dateTime = v.toDateTime();
        return dateTime.isValid() ? QJsonValue(dateTime.toUTC().toString(Qt::ISODateWithMs))
                                  : QJsonValue(QJsonValue::Null);
    }
    case QMetaType::QStringList: {
        QJsonArray arr;
        if (raw) {
            const auto& list = *static_cast<const QStringList*>(raw);
            for (const QString& s : list) {
                arr.append(s);
            }
            return arr;
        }
        const QStringList list = v.toStringList();
        for (const QString& s : list) {
            arr.append(s);
        }
        return arr;
    }
    case QMetaType::QVariantList:
        return raw ? listToJson(*static_cast<const QVariantList*>(raw), nesting) : listToJson(v.toList(), nesting);
    case QMetaType::QVariantMap:
        return raw ? mapToJson(*static_cast<const QVariantMap*>(raw), nesting) : mapToJson(v.toMap(), nesting);
    case QMetaType::QVariantHash:
        return raw ? mapToJson(*static_cast<const QVariantHash*>(raw), nesting) : mapToJson(v.toHash(), nesting);
    case QMetaType::QJsonValue:
        return raw ? *static_cast<const QJsonValue*>(raw) : v.toJsonValue();
    case QMetaType::QJsonObject:
        return raw ? QJsonValue(*static_cast<const QJsonObject*>(raw)) : QJsonValue(v.toJsonObject());
    case QMetaType::QJsonArray:
        return raw ? QJsonValue(*static_cast<const QJsonArray*>(raw)) : QJsonValue(v.toJsonArray());
    case QMetaType::QJsonDocument: {
        if (raw) {
            const auto& document = *static_cast<const QJsonDocument*>(raw);
            if (document.isObject()) {
                return document.object();
            }
            return document.isArray() ? QJsonValue(document.array()) : QJsonValue(QJsonValue::Null);
        }
        const QJsonDocument document = v.toJsonDocument();
        if (document.isObject()) {
            return document.object();
        }
        return document.isArray() ? QJsonValue(document.array()) : QJsonValue(QJsonValue::Null);
    }
    case QMetaType::QByteArray:
    case QMetaType::QChar:
    case QMetaType::Char16:
    case QMetaType::Char32:
        // Text. The container test below would take a QByteArray for a
        // list of its bytes.
        return v.toString();
    default:
        break;
    }
    // A container that Qt can iterate, such as QList<int> or
    // QMap<QString, int>. Without this it would go out as "".
    if (v.canConvert<QVariantList>()) {
        return listToJson(v.toList(), nesting);
    }
    if (v.canConvert<QVariantMap>()) {
        return mapToJson(v.toMap(), nesting);
    }
    // Another type: the string form, so that the wire gains no JSON shape
    // of its own for each metatype.
    return v.toString();
}

} // namespace

} // namespace PhosphorIpc
