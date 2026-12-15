// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/CompiledSchema.h>
#include <PhosphorConfig/IBackend.h>
#include <PhosphorConfig/IGroupPathResolver.h>
#include <PhosphorConfig/Schema.h>
#include <PhosphorConfig/Store.h>

#include <QDebug>
#include <QJsonArray>
#include <QJsonValue>
#include <QMetaType>

#include <array>
#include <cstddef>
#include <limits>
#include <memory_resource>
#include <vector>

namespace PhosphorConfig {

// ─── Store::Private ──────────────────────────────────────────────────────────

class Store::Private
{
public:
    Private(IBackend* backendIn, Schema schemaIn)
        : backend(backendIn)
        , schema(std::move(schemaIn))
    {
    }

    IBackend* backend; // non-owning — lifetime managed by the caller
    Schema schema;
    CompiledSchema compiled;
};

// ─── Variant dispatch helpers ────────────────────────────────────────────────
// write() takes a QVariant; we need to dispatch to the right typed write on
// IGroup to preserve JSON types (writing "true" as a string would round-trip
// as a string, not a bool). The helpers below centralize the switch so both
// write() and reset() share it.

namespace {

void writeVariantTo(IGroup& g, const QString& key, const QVariant& value)
{
    // Narrowing guard for 64-bit integer types: if the value doesn't fit in
    // a 32-bit int, persist as a string so the value survives the round-trip
    // instead of being silently truncated. IGroup has no writeInt64 today;
    // extend the interface if precise typing becomes necessary.
    auto writeInt64 = [&](qlonglong v) {
        if (v >= std::numeric_limits<int>::min() && v <= std::numeric_limits<int>::max()) {
            g.writeInt(key, static_cast<int>(v));
        } else {
            qWarning("PhosphorConfig::Store: int64 value %lld for key '%s' does not fit in int — storing as string",
                     static_cast<long long>(v), qPrintable(key));
            g.writeString(key, QString::number(v));
        }
    };
    auto writeUint64 = [&](qulonglong v) {
        if (v <= static_cast<qulonglong>(std::numeric_limits<int>::max())) {
            g.writeInt(key, static_cast<int>(v));
        } else {
            qWarning("PhosphorConfig::Store: uint64 value %llu for key '%s' does not fit in int — storing as string",
                     static_cast<unsigned long long>(v), qPrintable(key));
            g.writeString(key, QString::number(v));
        }
    };

    switch (value.typeId()) {
    case QMetaType::Bool:
        g.writeBool(key, value.toBool());
        break;
    case QMetaType::Int:
        g.writeInt(key, value.toInt());
        break;
    case QMetaType::UInt:
        // UInt values > INT_MAX would wrap if cast directly. Route through
        // the same range-check as ULongLong so oversized values are
        // persisted as strings rather than silently corrupted.
        writeUint64(value.toUInt());
        break;
    case QMetaType::LongLong:
        writeInt64(value.toLongLong());
        break;
    case QMetaType::ULongLong:
        writeUint64(value.toULongLong());
        break;
    case QMetaType::Double:
    case QMetaType::Float:
        g.writeDouble(key, value.toDouble());
        break;
    case QMetaType::QColor:
        g.writeColor(key, value.value<QColor>());
        break;
    case QMetaType::QString:
        g.writeString(key, value.toString());
        break;
    case QMetaType::QVariantList:
        // Native-JSON write: the backend (JsonBackend) stores the array
        // directly in the JSON document, no string round-trip. A backend
        // without native JSON nodes inherits IGroup's default writeJson,
        // which stores compact JSON text that its default readJson parses
        // back, so the read side below still sees a native array.
        g.writeJson(key, QJsonArray::fromVariantList(value.toList()));
        break;
    case QMetaType::QStringList:
        // Same native-array shape as QVariantList — without this case a
        // QStringList fell to the string fallback (a joined scalar), which
        // the array-expecting read path then rejected back to the default.
        g.writeJson(key, QJsonArray::fromStringList(value.toStringList()));
        break;
    case QMetaType::QVariantMap:
        g.writeJson(key, QJsonObject::fromVariantMap(value.toMap()));
        break;
    default:
        // Fall back to string representation. Consumers that need other
        // exact types should add an expectedType to KeyDef and we can
        // extend the dispatch.
        g.writeString(key, value.toString());
        break;
    }
}

QVariant readVariantAs(const IGroup& g, const QString& key, const QVariant& defaultValue,
                       QMetaType::Type expectedType = QMetaType::UnknownType)
{
    // expectedType is the authoritative type source when set. Falling back to
    // defaultValue.typeId() keeps legacy callers working but means a KeyDef
    // declaring expectedType=Int with an Invalid/unrelated default would be
    // read as a string — a latent but real bug if a future caller leaves the
    // default empty while setting the expected type.
    const int typeId =
        (expectedType != QMetaType::UnknownType) ? static_cast<int>(expectedType) : defaultValue.typeId();
    switch (typeId) {
    case QMetaType::Bool:
        return QVariant(g.readBool(key, defaultValue.toBool()));
    case QMetaType::Int:
        return QVariant(g.readInt(key, defaultValue.toInt()));
    case QMetaType::UInt: {
        // writeVariantTo routes UInt through writeUint64, which persists a
        // value above INT_MAX as a STRING — without this branch readInt would
        // parse-fail and silently return the default, dropping the stored
        // value (the same write/read asymmetry the LongLong and ULongLong
        // branches below guard against).
        if (!g.hasKey(key)) {
            return QVariant(defaultValue.toUInt());
        }
        const QString raw = g.readString(key);
        if (!raw.isEmpty()) {
            bool ok = false;
            const uint parsed = raw.toUInt(&ok);
            if (ok) {
                return QVariant(parsed);
            }
        }
        const int asInt = g.readInt(key, defaultValue.toInt());
        return QVariant(asInt < 0 ? 0U : static_cast<uint>(asInt));
    }
    case QMetaType::LongLong: {
        // writeVariantTo persists out-of-range int64 values as strings (see
        // writeInt64 below) so readInt(...) would parse-fail and silently
        // fall back to the default, dropping the stored value. Read as
        // string first and parse with toLongLong, falling through to
        // readInt for values written as native JSON numbers.
        if (!g.hasKey(key)) {
            return QVariant(defaultValue.toLongLong());
        }
        const QString raw = g.readString(key);
        if (!raw.isEmpty()) {
            bool ok = false;
            const qlonglong parsed = raw.toLongLong(&ok);
            if (ok) {
                return QVariant(parsed);
            }
        }
        // Either empty string or non-parseable — fall back to readInt so
        // values written via writeInt still round-trip, then widen.
        return QVariant(static_cast<qlonglong>(g.readInt(key, defaultValue.toInt())));
    }
    case QMetaType::ULongLong: {
        if (!g.hasKey(key)) {
            return QVariant(defaultValue.toULongLong());
        }
        const QString raw = g.readString(key);
        if (!raw.isEmpty()) {
            bool ok = false;
            const qulonglong parsed = raw.toULongLong(&ok);
            if (ok) {
                return QVariant(parsed);
            }
        }
        const int asInt = g.readInt(key, defaultValue.toInt());
        return QVariant(asInt < 0 ? 0ULL : static_cast<qulonglong>(asInt));
    }
    case QMetaType::Double:
    case QMetaType::Float:
        return QVariant(g.readDouble(key, defaultValue.toDouble()));
    case QMetaType::QColor:
        return QVariant::fromValue(g.readColor(key, defaultValue.value<QColor>()));
    case QMetaType::QVariantList: {
        const QJsonValue v = g.readJson(key);
        if (v.isArray()) {
            return QVariant(v.toArray().toVariantList());
        }
        // Native only. Anything else, a JSON-ENCODED STRING included, is
        // malformed: a consumer whose data predates the native-JSON path
        // brings it up to date in its own schema migration rather than
        // leaning on the read path to parse strings.
        //
        // Absent or malformed → schema default. Some consumers
        // (settings/validation tests) explicitly assert default-on-corrupt
        // for trigger lists, so this stays default-eager. The typed
        // `Store::read<QVariantMap>` path uses a stricter
        // absent-vs-malformed distinction for the Settings layer's own
        // needs.
        return defaultValue;
    }
    case QMetaType::QStringList: {
        // Same native-JSON-array shape as QVariantList; without this case a
        // QStringList-typed key would fall to the string branch and a stored
        // list would read back as a single coerced string.
        const QJsonValue v = g.readJson(key);
        if (v.isArray()) {
            QStringList out;
            const QJsonArray arr = v.toArray();
            out.reserve(arr.size());
            for (const QJsonValue& item : arr) {
                out.append(item.toString());
            }
            return QVariant(out);
        }
        // Native only, as for QVariantList above.
        return defaultValue;
    }
    case QMetaType::QVariantMap: {
        const QJsonValue v = g.readJson(key);
        if (v.isObject()) {
            return QVariant(v.toObject().toVariantMap());
        }
        // Native only, as for QVariantList above.
        return defaultValue;
    }
    case QMetaType::QString:
    default:
        return QVariant(g.readString(key, defaultValue.toString()));
    }
}

QVariant readVariantDirect(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    const QString& group = compiled.keyGroupName(keyIndex);
    const QString& key = compiled.keyName(keyIndex);
    const QVariant& defaultValue = compiled.defaultValue(keyIndex);
    switch (compiled.effectiveTypeId(keyIndex)) {
    case QMetaType::Bool:
        return QVariant(backend.readGroupBool(group, key, compiled.defaultBool(keyIndex)));
    case QMetaType::Int:
        return QVariant(backend.readGroupInt(group, key, compiled.defaultInt(keyIndex)));
    case QMetaType::UInt: {
        if (!backend.groupHasKey(group, key)) {
            return QVariant(defaultValue.toUInt());
        }
        const QString raw = backend.readGroupString(group, key);
        if (!raw.isEmpty()) {
            bool ok = false;
            const uint parsed = raw.toUInt(&ok);
            if (ok) {
                return QVariant(parsed);
            }
        }
        const int asInt = backend.readGroupInt(group, key, compiled.defaultInt(keyIndex));
        return QVariant(asInt < 0 ? 0U : static_cast<uint>(asInt));
    }
    case QMetaType::LongLong: {
        if (!backend.groupHasKey(group, key)) {
            return QVariant(defaultValue.toLongLong());
        }
        const QString raw = backend.readGroupString(group, key);
        if (!raw.isEmpty()) {
            bool ok = false;
            const qlonglong parsed = raw.toLongLong(&ok);
            if (ok) {
                return QVariant(parsed);
            }
        }
        return QVariant(static_cast<qlonglong>(backend.readGroupInt(group, key, compiled.defaultInt(keyIndex))));
    }
    case QMetaType::ULongLong: {
        if (!backend.groupHasKey(group, key)) {
            return QVariant(defaultValue.toULongLong());
        }
        const QString raw = backend.readGroupString(group, key);
        if (!raw.isEmpty()) {
            bool ok = false;
            const qulonglong parsed = raw.toULongLong(&ok);
            if (ok) {
                return QVariant(parsed);
            }
        }
        const int asInt = backend.readGroupInt(group, key, compiled.defaultInt(keyIndex));
        return QVariant(asInt < 0 ? 0ULL : static_cast<qulonglong>(asInt));
    }
    case QMetaType::Double:
    case QMetaType::Float:
        return QVariant(backend.readGroupDouble(group, key, compiled.defaultDouble(keyIndex)));
    case QMetaType::QColor:
        return QVariant::fromValue(backend.readGroupColor(group, key, compiled.defaultColor(keyIndex)));
    case QMetaType::QVariantList: {
        const QJsonValue v = backend.readGroupJson(group, key);
        if (v.isArray()) {
            return QVariant(v.toArray().toVariantList());
        }
        return defaultValue;
    }
    case QMetaType::QStringList: {
        const QJsonValue v = backend.readGroupJson(group, key);
        if (v.isArray()) {
            QStringList out;
            const QJsonArray arr = v.toArray();
            out.reserve(arr.size());
            for (const QJsonValue& item : arr) {
                out.append(item.toString());
            }
            return QVariant(out);
        }
        return defaultValue;
    }
    case QMetaType::QVariantMap: {
        const QJsonValue v = backend.readGroupJson(group, key);
        if (v.isObject()) {
            return QVariant(v.toObject().toVariantMap());
        }
        return defaultValue;
    }
    case QMetaType::QString:
    default:
        return QVariant(backend.readGroupString(group, key, compiled.defaultString(keyIndex)));
    }
}

/// Whether a stored QVariantMap/QVariantList key holds a value the read
/// path can recover: a native JSON object/array, exactly what readVariantAs
/// accepts. Anything else, a JSON-encoded string included, is the corrupt
/// case the absent-vs-malformed contract exists for.
bool storedBlobIsWellFormed(const IGroup& g, const QString& key, QMetaType::Type expectedType)
{
    const QJsonValue rawJson = g.readJson(key);
    return expectedType == QMetaType::QVariantMap ? rawJson.isObject() : rawJson.isArray();
}

} // namespace

// ─── Store ───────────────────────────────────────────────────────────────────

Store::Store(IBackend* backend, Schema schema, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>(backend, std::move(schema)))
{
    // qFatal, not Q_ASSERT_X: the resolver / version-stamp / migration blocks
    // at the end of this constructor dereference d->backend unconditionally for
    // any non-trivial schema, and every accessor below (sync, commit, group,
    // readVariant, write) does the same for the store's whole lifetime — the
    // backend is borrowed once and never reset. Q_ASSERT_X compiles out under
    // NDEBUG, so a null backend was a debug abort and a release segfault.
    //
    // Guarding the accessors instead would be dead code: construction itself
    // already dereferences, so no Store with a null backend can reach them. And
    // a backend-less Store that merely returned defaults would be worse than
    // the crash — every read would answer the schema default and every write
    // would be silently discarded, which is the config equivalent of failing
    // open. Matches LayoutRegistry's ctor, fatal for the same reason.
    if (backend == nullptr) {
        qFatal("PhosphorConfig::Store: backend is required — the store dereferences it on every read and write");
    }

    // Schema invariant: when a KeyDef declares both `expectedType` AND a
    // non-Invalid `defaultValue`, the default's typeId must match
    // `expectedType`. A mismatch silently routes reads through the wrong
    // branch of `readVariantAs`'s switch, producing surprising effective
    // values. Debug builds fail fast at Store construction; release builds
    // convert the stored default to the declared type in place, so every
    // downstream consumer — notably the exportToJson/defaultsToJson snapshot
    // pair — sees one consistent type either way.
    for (auto groupIt = d->schema.groups.begin(); groupIt != d->schema.groups.end(); ++groupIt) {
        for (auto& def : groupIt.value()) {
            // A declared expectedType paired with an INVALID default is its
            // own hazard under sparse persistence: the canonical-default
            // compare in write() can never be true against an invalid
            // QVariant, so such a key silently opts out of the prune and its
            // stored value freezes forever. Warn loudly; the read side still
            // behaves (readVariantAs dispatches on expectedType).
            if (def.expectedType != QMetaType::UnknownType && !def.defaultValue.isValid()) {
                qWarning(
                    "PhosphorConfig::Store: schema KeyDef [%s.%s] declares expectedType %d with an invalid "
                    "defaultValue — the key can never be pruned to absence by sparse persistence.",
                    qPrintable(groupIt.key()), qPrintable(def.key), int(def.expectedType));
                continue;
            }
            if (def.expectedType == QMetaType::UnknownType || !def.defaultValue.isValid()
                || def.defaultValue.typeId() == int(def.expectedType)) {
                continue;
            }
            Q_ASSERT_X(false, "PhosphorConfig::Store",
                       qPrintable(QStringLiteral("Schema KeyDef [%1.%2]: defaultValue typeId %3 != expectedType %4")
                                      .arg(groupIt.key(), def.key)
                                      .arg(def.defaultValue.typeId())
                                      .arg(int(def.expectedType))));
            QVariant converted = def.defaultValue;
            if (converted.convert(QMetaType(def.expectedType))) {
                def.defaultValue = converted;
            } else {
                qWarning(
                    "PhosphorConfig::Store: schema KeyDef [%s.%s]: defaultValue typeId %d does not match "
                    "expectedType %d and cannot be converted — reads will fall back to the mismatched default.",
                    qPrintable(groupIt.key()), qPrintable(def.key), def.defaultValue.typeId(), int(def.expectedType));
            }
        }
    }

    // Compile flat O(1) SoA lookup tables and precomputed defaults after
    // normalizing the schema defaults above.
    d->compiled.compile(d->schema);

    // Path resolver: install via the backend's polymorphic hook. Backends
    // without a resolver concept inherit the no-op default, so the call is
    // cheap and safe.
    //
    // Shared-backend safety: refuse to clobber an existing resolver since
    // multiple Stores can share one backend (see class docs). The first
    // attached resolver wins; later Stores must either declare a compatible
    // resolver or rely on the one already installed by their host.
    if (d->schema.pathResolver) {
        if (auto existing = d->backend->pathResolver()) {
            if (existing != d->schema.pathResolver) {
                qWarning(
                    "PhosphorConfig::Store: backend already has a path resolver attached — refusing to "
                    "overwrite. Stores sharing a backend must agree on the resolver.");
            }
        } else {
            d->backend->setPathResolver(d->schema.pathResolver);
        }
    }

    // Version stamp: same polymorphic-hook pattern as the resolver. The
    // no-op default on IBackend means a QSettings-backed Store silently
    // skips stamping, which matches pre-polymorphic behavior. JsonBackend
    // overrides to persist the stamp through its next sync().
    if (!d->schema.versionKey.isEmpty()) {
        const auto [existingKey, existingVersion] = d->backend->versionStamp();
        if (existingKey.isEmpty()) {
            d->backend->setVersionStamp(d->schema.versionKey, d->schema.version);
        } else if (existingKey != d->schema.versionKey || existingVersion != d->schema.version) {
            qWarning(
                "PhosphorConfig::Store: backend already has a version stamp ('%s' = %d) — refusing to "
                "overwrite with ('%s' = %d). Stores sharing a backend must agree on the version stamp.",
                qPrintable(existingKey), existingVersion, qPrintable(d->schema.versionKey), d->schema.version);
        }
    }

    // Migration chain: route through IBackend::applyMigration. Backends that
    // support it (JsonBackend) take a snapshot, run the chain, and commit
    // atomically on a version bump. Backends that don't (in-memory mocks
    // without a JSON root) inherit the no-op default that
    // returns false — surfaced here as a qWarning so a silently-dropped
    // migration chain doesn't become a runtime surprise.
    if (!d->schema.migrations.isEmpty()) {
        if (!d->backend->applyMigration(d->schema)) {
            qWarning(
                "PhosphorConfig::Store: schema declares %lld migration step(s) but the backend did not commit "
                "them — it has no migration support, could not write, or could not read its store. Migrations "
                "will NOT run this session.",
                static_cast<long long>(d->schema.migrations.size()));
        }
    }
}

Store::~Store() = default;

IBackend* Store::backend() const
{
    return d->backend;
}

const Schema& Store::schema() const
{
    return d->schema;
}

const CompiledSchema& Store::compiledSchema() const noexcept
{
    return d->compiled;
}

KeyHandle Store::keyHandle(const QString& group, const QString& key) const noexcept
{
    return d->compiled.findKey(group, key);
}

bool Store::sync()
{
    return d->backend->sync();
}

bool Store::commit()
{
    return d->backend->commit();
}

QVariant Store::readVariant(const QString& group, const QString& key) const
{
    const KeyHandle handle = d->compiled.findKey(group, key);
    if (!handle.isValid()) {
        return {};
    }
    QVariant value = readVariantDirect(*d->backend, d->compiled, handle.index);
    if (d->compiled.hasValidator(handle.index)) {
        value = d->compiled.applyValidator(handle.index, value);
    }
    return value;
}

bool Store::hasExplicitValue(const QString& group, const QString& key) const
{
    if (!d->compiled.findKey(group, key).isValid()) {
        return false;
    }
    return d->backend->groupHasKey(group, key);
}

void Store::write(const QString& group, const QString& key, const QVariant& value)
{
    const KeyHandle handle = d->compiled.findKey(group, key);
    if (!handle.isValid()) {
        qWarning("PhosphorConfig::Store: rejecting write to undeclared key %s/%s", qPrintable(group), qPrintable(key));
        return;
    }
    const uint32_t idx = handle.index;
    const QMetaType::Type expectedType = d->compiled.expectedType(idx);
    const bool hasVal = d->compiled.hasValidator(idx);

    QVariant coerced = hasVal ? d->compiled.applyValidator(idx, value) : value;
    if (expectedType != QMetaType::UnknownType && coerced.typeId() != static_cast<int>(expectedType)) {
        qWarning("PhosphorConfig::Store: write to %s/%s with type %s, schema expected %s", qPrintable(group),
                 qPrintable(key), QMetaType(coerced.typeId()).name(), QMetaType(expectedType).name());
    }

    const QVariant& defaultValue = d->compiled.defaultValue(idx);
    // Sparse persistence: default-equal values are stored as absence so future
    // default changes take effect automatically. Compare against the
    // validator-canonicalized default so a non-canonical default spelling does
    // not defeat the equality check.
    const QVariant& canonicalDefault = d->compiled.canonicalDefault(idx);
    {
        // Use the persisted view because every decision below applies to disk
        // state, not to a read-only overlay installed on the backend.
        auto g = d->backend->persistedGroup(group);
        const bool present = g->hasKey(key);
        if (coerced == canonicalDefault) {
            if (!present) {
                return;
            }
            const QVariant current = readVariantAs(*g, key, defaultValue, expectedType);
            // A present malformed structured blob also reads back as the
            // default. Warn before deleting the corrupt bytes.
            if (d->compiled.isStructured(idx) && !storedBlobIsWellFormed(*g, key, expectedType)) {
                qWarning("PhosphorConfig::Store: discarding malformed stored blob for %s/%s while pruning",
                         qPrintable(group), qPrintable(key));
            }
            g->deleteKey(key);
            // Compare observable values so pruning a frozen default stays
            // silent when the validated value does not change.
            const QVariant observedCurrent = hasVal ? d->compiled.applyValidator(idx, current) : current;
            if (observedCurrent == coerced) {
                return;
            }
        } else {
            // Compare against the raw stored value rather than the validated
            // value so a canonicalizing write can rewrite a non-canonical disk
            // spelling.
            if (present) {
                const QVariant current = readVariantAs(*g, key, defaultValue, expectedType);
                if (current == coerced) {
                    return;
                }
            }
            writeVariantTo(*g, key, coerced);
        }
    }
    // Release the IGroup handle above before emitting changed() so a slot that
    // writes re-entrantly does not hit the backend single-active-group guard.
    Q_EMIT changed(group, key);
}

void Store::reset(const QString& group, const QString& key)
{
    if (!d->compiled.findKey(group, key).isValid()) {
        return;
    }
    // Use the persisted view and release the group handle before emitting
    // changed(). Delete rather than stamp the default under sparse persistence.
    {
        auto g = d->backend->persistedGroup(group);
        if (!g->hasKey(key)) {
            return;
        }
        g->deleteKey(key);
    }
    Q_EMIT changed(group, key);
}

void Store::resetGroup(const QString& group)
{
    const GroupHandle gHandle = d->compiled.findGroup(group);
    if (!gHandle.isValid()) {
        return;
    }
    const uint32_t start = d->compiled.groupKeyStart(gHandle.index);
    const uint32_t end = start + d->compiled.groupKeyCount(gHandle.index);

    // Collect reset keys first, then release the persisted IGroup handle before
    // emitting changed() so slots can read or write re-entrantly.
    std::array<std::byte, 1024> stackBuf;
    std::pmr::monotonic_buffer_resource arena(stackBuf.data(), stackBuf.size());
    std::pmr::vector<uint32_t> resetIndices(&arena);
    resetIndices.reserve(end - start);
    {
        auto g = d->backend->persistedGroup(group);
        for (uint32_t k = start; k < end; ++k) {
            const QString& key = d->compiled.keyName(k);
            if (!g->hasKey(key)) {
                continue;
            }
            g->deleteKey(key);
            resetIndices.push_back(k);
        }
    }
    for (uint32_t k : resetIndices) {
        Q_EMIT changed(group, d->compiled.keyName(k));
    }
}

void Store::resetAll()
{
    const uint32_t count = d->compiled.groupCount();
    for (uint32_t gi = 0; gi < count; ++gi) {
        resetGroup(d->compiled.groupName(gi));
    }
}

QJsonObject Store::exportToJson() const
{
    QJsonObject out;
    const uint32_t gCount = d->compiled.groupCount();
    for (uint32_t gi = 0; gi < gCount; ++gi) {
        const QString& groupName = d->compiled.groupName(gi);
        const uint32_t start = d->compiled.groupKeyStart(gi);
        const uint32_t end = start + d->compiled.groupKeyCount(gi);
        QJsonObject groupObj;
        // Open one effective group handle per group so export includes defaults
        // and any active overlay while keeping a single backend lookup per group.
        auto g = d->backend->group(groupName);
        for (uint32_t k = start; k < end; ++k) {
            const QString& key = d->compiled.keyName(k);
            QVariant value = readVariantAs(*g, key, d->compiled.defaultValue(k), d->compiled.expectedType(k));
            if (d->compiled.hasValidator(k)) {
                value = d->compiled.applyValidator(k, value);
            }
            groupObj[key] = QJsonValue::fromVariant(value);
        }
        out[groupName] = groupObj;
    }
    if (!d->schema.versionKey.isEmpty()) {
        out[d->schema.versionKey] = d->schema.version;
    }
    return out;
}

QJsonObject Store::defaultsToJson() const
{
    QJsonObject out;
    const uint32_t gCount = d->compiled.groupCount();
    for (uint32_t gi = 0; gi < gCount; ++gi) {
        const QString& groupName = d->compiled.groupName(gi);
        const uint32_t start = d->compiled.groupKeyStart(gi);
        const uint32_t end = start + d->compiled.groupKeyCount(gi);
        QJsonObject groupObj;
        for (uint32_t k = start; k < end; ++k) {
            // exportDefault() precomputes coerceDefaultForExport() + validator
            // so defaultsToJson() matches exportToJson() on a clean backend.
            groupObj[d->compiled.keyName(k)] = d->compiled.exportDefault(k);
        }
        out[groupName] = groupObj;
    }
    if (!d->schema.versionKey.isEmpty()) {
        out[d->schema.versionKey] = d->schema.version;
    }
    return out;
}

bool Store::importFromJson(const QJsonObject& snapshot)
{
    if (!d->schema.versionKey.isEmpty() && snapshot.contains(d->schema.versionKey)) {
        const QJsonValue versionValue = snapshot.value(d->schema.versionKey);
        if (!versionValue.isDouble()) {
            qWarning(
                "PhosphorConfig::Store::importFromJson: snapshot '%s' is not a JSON number — refusing import "
                "(malformed snapshot).",
                qPrintable(d->schema.versionKey));
            return false;
        }
        const int snapshotVersion = versionValue.toInt();
        if (snapshotVersion != d->schema.version) {
            qWarning(
                "PhosphorConfig::Store::importFromJson: snapshot version %d does not match schema version %d — "
                "refusing import. Run MigrationRunner on the snapshot first.",
                snapshotVersion, d->schema.version);
            return false;
        }
    }

    const uint32_t gCount = d->compiled.groupCount();
    for (uint32_t gi = 0; gi < gCount; ++gi) {
        const QString& groupName = d->compiled.groupName(gi);
        const auto groupIt = snapshot.constFind(groupName);
        if (groupIt == snapshot.constEnd()) {
            continue;
        }
        const QJsonObject groupObj = groupIt.value().toObject();
        const uint32_t start = d->compiled.groupKeyStart(gi);
        const uint32_t end = start + d->compiled.groupKeyCount(gi);
        for (uint32_t k = start; k < end; ++k) {
            const QString& key = d->compiled.keyName(k);
            const auto keyIt = groupObj.constFind(key);
            if (keyIt == groupObj.constEnd()) {
                continue;
            }
            QVariant value = keyIt.value().toVariant();
            const QMetaType::Type expectedType = d->compiled.expectedType(k);
            if (expectedType != QMetaType::UnknownType && value.typeId() != static_cast<int>(expectedType)) {
                QVariant converted = value;
                if (converted.convert(QMetaType(expectedType))) {
                    value = converted;
                }
            }
            // Pre-compare against the persisted observable value so an import
            // does not prune frozen defaults or dirty the backend when nothing
            // observable changed. Malformed structured blobs bypass the
            // short-circuit so write() repairs them with a warning.
            const bool structuredKey = d->compiled.isStructured(k);
            bool mayShortCircuit = true;
            QVariant stored;
            {
                auto g = d->backend->persistedGroup(groupName);
                if (structuredKey) {
                    mayShortCircuit = !g->hasKey(key) || storedBlobIsWellFormed(*g, key, expectedType);
                }
                stored = readVariantAs(*g, key, d->compiled.defaultValue(k), expectedType);
            }
            if (mayShortCircuit) {
                const bool hasVal = d->compiled.hasValidator(k);
                const QVariant incoming = hasVal ? d->compiled.applyValidator(k, value) : value;
                const QVariant observedStored = hasVal ? d->compiled.applyValidator(k, stored) : stored;
                if (incoming == observedStored) {
                    continue;
                }
            }
            write(groupName, key, value);
        }
    }
    return true;
}

// ─── Templated read<T> ───────────────────────────────────────────────────────

namespace {
template<typename T>
T applyCompiledValidator(const CompiledSchema& compiled, uint32_t keyIndex, T value)
{
    if (!compiled.hasValidator(keyIndex)) {
        return value;
    }
    const QVariant coerced = compiled.applyValidator(keyIndex, QVariant::fromValue(value));
    if (!coerced.canConvert<T>()) {
        return value;
    }
    return coerced.value<T>();
}

template<typename T>
T readTypedDirect(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex);

template<>
QString readTypedDirect<QString>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    return backend.readGroupString(compiled.keyGroupName(keyIndex), compiled.keyName(keyIndex),
                                   compiled.defaultString(keyIndex));
}

template<>
int readTypedDirect<int>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    return backend.readGroupInt(compiled.keyGroupName(keyIndex), compiled.keyName(keyIndex),
                                compiled.defaultInt(keyIndex));
}

template<>
bool readTypedDirect<bool>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    return backend.readGroupBool(compiled.keyGroupName(keyIndex), compiled.keyName(keyIndex),
                                 compiled.defaultBool(keyIndex));
}

template<>
double readTypedDirect<double>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    return backend.readGroupDouble(compiled.keyGroupName(keyIndex), compiled.keyName(keyIndex),
                                   compiled.defaultDouble(keyIndex));
}

template<>
QColor readTypedDirect<QColor>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    return backend.readGroupColor(compiled.keyGroupName(keyIndex), compiled.keyName(keyIndex),
                                  compiled.defaultColor(keyIndex));
}

// Structured types distinguish absent keys (return schema default) from
// present malformed values (return an empty container). Pass Undefined as the
// fallback so a stored JSON null stays distinct from absence and present
// well-formed keys pay one backend lookup.
template<>
QVariantMap readTypedDirect<QVariantMap>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    const QString& group = compiled.keyGroupName(keyIndex);
    const QString& key = compiled.keyName(keyIndex);
    const QJsonValue v = backend.readGroupJson(group, key, QJsonValue(QJsonValue::Undefined));
    if (v.isObject()) {
        return v.toObject().toVariantMap();
    }
    if (v.isUndefined() && !backend.groupHasKey(group, key)) {
        return compiled.defaultValue(keyIndex).toMap();
    }
    return QVariantMap{};
}

template<>
QVariantList readTypedDirect<QVariantList>(IBackend& backend, const CompiledSchema& compiled, uint32_t keyIndex)
{
    const QString& group = compiled.keyGroupName(keyIndex);
    const QString& key = compiled.keyName(keyIndex);
    const QJsonValue v = backend.readGroupJson(group, key, QJsonValue(QJsonValue::Undefined));
    if (v.isArray()) {
        return v.toArray().toVariantList();
    }
    if (v.isUndefined() && !backend.groupHasKey(group, key)) {
        return compiled.defaultValue(keyIndex).toList();
    }
    return QVariantList{};
}

template<typename T>
T readDeclared(const CompiledSchema& compiled, IBackend* backend, const QString& group, const QString& key, T fallback)
{
    const KeyHandle handle = compiled.findKey(group, key);
    if (!handle.isValid()) {
        return fallback;
    }
    return applyCompiledValidator(compiled, handle.index, readTypedDirect<T>(*backend, compiled, handle.index));
}

template<typename T>
T readByHandle(const CompiledSchema& compiled, IBackend* backend, KeyHandle handle, T fallback)
{
    if (!compiled.isValid(handle)) {
        return fallback;
    }
    return applyCompiledValidator(compiled, handle.index, readTypedDirect<T>(*backend, compiled, handle.index));
}
} // namespace

template<>
QString Store::read<QString>(const QString& group, const QString& key) const
{
    return readDeclared<QString>(d->compiled, d->backend, group, key, QString());
}

template<>
int Store::read<int>(const QString& group, const QString& key) const
{
    return readDeclared<int>(d->compiled, d->backend, group, key, 0);
}

template<>
bool Store::read<bool>(const QString& group, const QString& key) const
{
    return readDeclared<bool>(d->compiled, d->backend, group, key, false);
}

template<>
double Store::read<double>(const QString& group, const QString& key) const
{
    return readDeclared<double>(d->compiled, d->backend, group, key, 0.0);
}

template<>
QColor Store::read<QColor>(const QString& group, const QString& key) const
{
    return readDeclared<QColor>(d->compiled, d->backend, group, key, QColor());
}

template<>
QVariantMap Store::read<QVariantMap>(const QString& group, const QString& key) const
{
    return readDeclared<QVariantMap>(d->compiled, d->backend, group, key, QVariantMap{});
}

template<>
QVariantList Store::read<QVariantList>(const QString& group, const QString& key) const
{
    return readDeclared<QVariantList>(d->compiled, d->backend, group, key, QVariantList{});
}

template<>
QString Store::read<QString>(KeyHandle handle) const
{
    return readByHandle<QString>(d->compiled, d->backend, handle, QString());
}

template<>
int Store::read<int>(KeyHandle handle) const
{
    return readByHandle<int>(d->compiled, d->backend, handle, 0);
}

template<>
bool Store::read<bool>(KeyHandle handle) const
{
    return readByHandle<bool>(d->compiled, d->backend, handle, false);
}

template<>
double Store::read<double>(KeyHandle handle) const
{
    return readByHandle<double>(d->compiled, d->backend, handle, 0.0);
}

template<>
QColor Store::read<QColor>(KeyHandle handle) const
{
    return readByHandle<QColor>(d->compiled, d->backend, handle, QColor());
}

template<>
QVariantMap Store::read<QVariantMap>(KeyHandle handle) const
{
    return readByHandle<QVariantMap>(d->compiled, d->backend, handle, QVariantMap{});
}

template<>
QVariantList Store::read<QVariantList>(KeyHandle handle) const
{
    return readByHandle<QVariantList>(d->compiled, d->backend, handle, QVariantList{});
}

// The explicit specializations above ARE the definitions — no separate
// "template Store::read<T>(...)" instantiation line is needed (and would be
// rejected because the primary template has no body in this TU).

} // namespace PhosphorConfig
