// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/phosphoripccore_export.h>

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaType>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QtTypes>

#include <optional>

// Wire-format definitions for the JSON-over-Unix-socket protocol the
// IpcRouter speaks. The router, IpcClient and the phosphorctl program
// share them, so the constants and parsers stay in lockstep.
// Mirrors the split of libs/phosphor-protocol (PhosphorProtocol/
// WindowTypes.h and WindowMarshalling.h). JSON is self-describing, so
// the header holds the type constants only, no Qt-marshalling code.
//
// Wire shape: one JSON object per line, '\n'-terminated, UTF-8. A line
// holds at most 1024 levels of nested arrays and objects, which is the
// limit of the JSON parser on both sides.
//
// CMake mirrors the protocol-version constant via the
// PHOSPHOR_IPC_PROTOCOL_VERSION compile definition so this header
// and the build agree at compile time. Bumped whenever the
// JSON shape on the wire changes incompatibly.

namespace PhosphorIpc {

constexpr int ProtocolVersion = 1;

// The longest request line that the router reads, its newline included,
// unless IpcRouter::setMaxRequestLineBytes() changes it. The router closes
// a connection that sends a longer one, which fails every request of that
// connection, so a client refuses such a request before it sends it.
// IpcClient does (IpcClient::setMaxRequestLineBytes).
inline constexpr qint64 MaxRequestLineBytes = 1024 * 1024;

// The most arguments of a call. A method with more parameters cannot be
// called through the router, which answers such a call with INVALID_ARG.
inline constexpr int MaxCallArgs = 10;

// The most entries that the `args` of a request holds. A line with more
// is malformed. No valid call comes near it, see MaxCallArgs.
inline constexpr qsizetype MaxRequestArgs = 4096;

#ifdef PHOSPHOR_IPC_PROTOCOL_VERSION
static_assert(PHOSPHOR_IPC_PROTOCOL_VERSION == ProtocolVersion,
              "CMake's PHOSPHOR_IPC_PROTOCOL_VERSION must match IpcProtocol.h's ProtocolVersion");
#endif

// Field names used across the wire. Declared as constexpr string
// literals so usage sites can pass them to QJsonObject without
// constructing QString, and the compiler catches typos at the
// definition site instead of letting them silently land in the
// wire format.
namespace Field {
constexpr auto Type = "type";
constexpr auto Id = "id";
constexpr auto Target = "target";
constexpr auto Fn = "fn";
constexpr auto Args = "args";
constexpr auto NoReply = "noReply";
constexpr auto Query = "query";
constexpr auto Signal = "signal";
constexpr auto SubscriptionId = "subscriptionId";
constexpr auto Result = "result";
constexpr auto Code = "code";
constexpr auto Message = "message";
constexpr auto Detail = "detail";
} // namespace Field

// Request `type` discriminator values. Sent by the client.
namespace RequestType {
constexpr auto Call = "call";
constexpr auto List = "list";
constexpr auto Schema = "schema";
constexpr auto Subscribe = "subscribe";
constexpr auto Unsubscribe = "unsubscribe";
} // namespace RequestType

// Response `type` discriminator values. Sent by the server.
namespace ResponseType {
constexpr auto Reply = "reply"; // call / list / schema result, subscribe / unsubscribe ack
// Pushed signal payload: to a subscriber (carries `subscriptionId`), or
// to one connection through IpcRouter::sendEvent (carries `target` and
// `signal` in place of a subscriptionId).
constexpr auto Event = "event";
// A failure. It has the id of the request that failed. It has no id for
// a line that the router could not read. Under the id of a subscription
// it ends that subscription.
constexpr auto Error = "error";
} // namespace ResponseType

// Error `code` strings the server returns. Stable across protocol
// version 1, adding new codes is safe; renaming or removing one
// is a protocol break. The router sends the first group itself. A target
// sends the second one, with IpcCallContext::sendErrorReply or
// IpcPendingReply::fail, so that each program names a case with the same
// code. A target can also define a code of its own for a case that this
// list does not have. Its documentation then lists the code. The router
// also sends SESSION_LOCKED and ACCESS_DENIED for the access check
// (IpcRouter::setAccessCheck), and CANCELED for a subscribe with a query
// that an unsubscribe ends before the answer.
namespace ErrorCode {
constexpr auto NoSuchTarget = "NO_SUCH_TARGET";
constexpr auto NoSuchFn = "NO_SUCH_FN";
constexpr auto NoSuchSignal = "NO_SUCH_SIGNAL";
constexpr auto NoSuchSubscription = "NO_SUCH_SUBSCRIPTION";
// A value of an argument is wrong. The detail names the argument
// (ErrorDetail::Argument), when one argument is at fault. A target sends
// it too, for a value of the right type that it refuses.
constexpr auto InvalidArg = "INVALID_ARG";
constexpr auto InvocationFailed = "INVOCATION_FAILED";
constexpr auto MalformedRequest = "MALFORMED_REQUEST";
// The call ran and failed, and the target gave no code
// (IpcCallContext::sendErrorReply or IpcPendingReply::fail). Also a deferral past the router's cap on waiting deferred
// calls.
constexpr auto CallFailed = "CALL_FAILED";
// The target deferred the call's reply and dropped the IpcPendingReply
// without answering it.
constexpr auto CallAbandoned = "CALL_ABANDONED";

// The object does not exist. Another kind of object has a code of the
// same form, NO_X.
constexpr auto NoWindow = "NO_WINDOW";
constexpr auto NoOutput = "NO_OUTPUT";
constexpr auto NoScreen = "NO_SCREEN";
constexpr auto NoWorkspace = "NO_WORKSPACE";
constexpr auto NoLayout = "NO_LAYOUT";
constexpr auto NoApp = "NO_APP";
// The session is locked, and the function does not work then.
constexpr auto SessionLocked = "SESSION_LOCKED";
// This caller cannot use the function.
constexpr auto AccessDenied = "ACCESS_DENIED";
// An open dialog blocks the surface.
constexpr auto DialogOpen = "DIALOG_OPEN";
// Another client holds it.
constexpr auto Busy = "BUSY";
// The function needs `confirm=true`.
constexpr auto NotConfirmed = "NOT_CONFIRMED";
// The service is not there.
constexpr auto Unavailable = "UNAVAILABLE";
// The object exists, but cannot do this.
constexpr auto NotSupported = "NOT_SUPPORTED";
// The user, an app or the client itself stopped the action.
constexpr auto Canceled = "CANCELED";
// The file was not written.
constexpr auto WriteFailed = "WRITE_FAILED";
} // namespace ErrorCode

// Members of the `detail` object of an INVALID_ARG error.
namespace ErrorDetail {
// The name of the argument, as the schema gives it.
constexpr auto Argument = "argument";
// The part of the argument that is wrong: a position in a list, or a path
// in an object.
constexpr auto Index = "index";
constexpr auto Path = "path";
} // namespace ErrorDetail

// Parsed request shape, populated by parseRequest from a single
// JSON line. A field that the line does not hold keeps its default.
// parseRequest checks the fields that each known type needs. The caller
// checks only that `type` is one it knows.
struct PHOSPHORIPCCORE_EXPORT Request
{
    QString type;
    qint64 id = 0;
    QString target;
    // The function of a call, or of the `query` of a subscribe. Empty for a
    // subscribe without a query. `args` belongs to it.
    QString fn;
    // Spelled `signalName`, not `signal`, to stay clear of the Qt keyword
    // `signals` and of signal() from <csignal>.
    QString signalName;
    qint64 subscriptionId = 0;
    QVariantList args;
    // A call that gets no reply and no error.
    bool noReply = false;
};

// Parse one NDJSON line into a Request. Returns std::nullopt and
// populates parseError on malformed input: invalid JSON, missing
// required `type` field, missing per-type required fields (`target`
// for call/schema/subscribe, `fn` for call, `signal` for subscribe,
// non-zero `subscriptionId` for unsubscribe), an `id` or
// `subscriptionId` that integerId() refuses, or an `args` value that is
// not an array of at most MaxRequestArgs entries, or a `noReply` of a call
// that is not a boolean, or a `query` of a subscribe that is not an object
// with a non-empty `fn` and valid `args`. An `id`, a
// `subscriptionId` or `args` that is absent or null takes its default.
// Callers are expected to reply with a MALFORMED_REQUEST error, also when
// the line holds `noReply`: it is no call that they can read.
//
// `requestId`, when given, gets the id of the line, also when a later
// check refuses the request, so that the error can name the request it
// answers. It is 0 for a line without a valid id.
//
// A subscribe needs no id. A subscription made without one has the id 0,
// which no unsubscribe can name: it ends with its connection.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT std::optional<Request> parseRequest(const QByteArray& line, QString* parseError,
                                                                         qint64* requestId = nullptr);

// The integer that a JSON `id` or `subscriptionId` holds. Nothing for a
// value that is not a number, has a fraction, or is outside the range
// from -2^53 to 2^53. In that range every JSON reader has the same
// integer for a number. Outside it a reader that keeps numbers as
// doubles rounds, and two ids become one.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT std::optional<qint64> integerId(const QJsonValue& value);

// Encoders, build the QJsonObject body for each response variant.
// The router serializes the object to bytes via writeLine() below.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QJsonObject buildReply(qint64 id, const QJsonValue& result);
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QJsonObject buildEvent(qint64 subscriptionId, const QJsonValue& args);
// An event addressed to one connection, not to a subscription: named by
// `target` and `signal` (IpcRouter::sendEvent).
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QJsonObject buildEvent(const QString& target, const QString& signalName,
                                                            const QJsonValue& args);
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QJsonObject buildError(qint64 id, const QString& code, const QString& message,
                                                            const QJsonObject& detail = {});

// Serialize a QJsonObject to a single NDJSON line, compact JSON
// followed by '\n'. Output is UTF-8 bytes ready to push into a
// QLocalSocket.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QByteArray writeLine(const QJsonObject& obj);

// Bytes as a string for the wire (base64), and back. variantToJson() reads a
// QByteArray as UTF-8 text, so a method that returns bytes returns
// bytesToJson() of them. bytesFromJson() gives nothing for a value that is
// not a string, or is not base64 with its padding.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QString bytesToJson(const QByteArray& bytes);
[[nodiscard]] PHOSPHORIPCCORE_EXPORT std::optional<QByteArray> bytesFromJson(const QJsonValue& value);

// Convert a QVariant to a JSON value. The router's call-return path and
// IpcTarget's emitEvent path share it, so the wire JSON has one shape.
//
// | Value | JSON |
// | --- | --- |
// | bool | boolean |
// | every integer type, char, signed char and unsigned char included | number |
// | float, double, qfloat16 | number, and null for NaN and the infinities |
// | QString, QChar, char16_t, char32_t | string |
// | QByteArray | string, the bytes read as UTF-8 |
// | QDateTime | string, ISO 8601 in UTC with milliseconds and a `Z` |
// | QStringList, QVariantList, a list or set that Qt can iterate | array |
// | QVariantMap, QVariantHash, a map with string keys | object |
// | QJsonValue, QJsonObject, QJsonArray, QJsonDocument | themselves |
// | QJSValue (what an untyped QML function returns) | its JavaScript value, once PhosphorIpc is loaded |
// | a type of registerVariantConverter() | the converted value |
// | an invalid QVariant, std::nullptr_t | null |
// | any other type | string, QVariant::toString() |
//
// A JavaScript object becomes an object, an array becomes an array, and
// a function becomes null. QVariant::toString() is empty for a type without a string form, such
// as a QObject pointer, a QPointF or a QRegularExpression.
//
// An integer in the range of qint64 keeps each digit on the wire, but a
// reader that keeps numbers as doubles, such as JavaScript, rounds one above
// 2^53. An unsigned value above the largest qint64 becomes the nearest double.
// Return a string where a reader needs each digit of one.
//
// A value with more than MaxVariantNesting levels of lists and maps becomes
// null, with a warning. So does a list that contains itself, which a
// script object makes that holds a list property of a C++ object. IpcRouter
// fails such a call.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT QJsonValue variantToJson(const QVariant& v);

// The most levels of lists and maps in a value of variantToJson. A reader
// that uses Qt takes 1024 levels in a line. A value of a registered
// converter counts as one more level. The levels inside a QJsonValue do not
// count: such a value cannot contain itself.
inline constexpr int MaxVariantNesting = 512;

// Turns a value of one type into a value that variantToJson knows.
using VariantConverter = QVariant (*)(const QVariant&);

// Makes variantToJson convert each value of `type` with `converter` first,
// for a type of a library that this one does not link. PhosphorIpc
// registers QJSValue this way when it is loaded. The converter runs for each
// value of the type, also inside a list or a map, and also for a result of a
// direct IpcRouter::invoke. Its result is converted again, so two converters
// must not convert into each other. Such a value passes MaxVariantNesting.
// A converter that returns a value of the same type has no JSON form for
// it, and the value goes out as null. `type` is a type that Qt has no
// built-in id for: variantToJson never asks for a converter of a built-in
// one. A second converter for a type replaces the first. Thread-safe.
PHOSPHORIPCCORE_EXPORT void registerVariantConverter(QMetaType type, VariantConverter converter);

} // namespace PhosphorIpc
