// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorConfig/JsonBackend.h>
#include <PhosphorConfig/MigrationRunner.h>
#include <PhosphorConfig/Schema.h>

#include <PhosphorFsLoader/FileLock.h>

#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>

#include <QtMath>

#include <algorithm>
#include <utility>

namespace PhosphorConfig {

// ─── Schema inline helpers ───────────────────────────────────────────────────

const KeyDef* Schema::findKey(const QString& group, const QString& key) const
{
    auto it = groups.constFind(group);
    if (it == groups.constEnd()) {
        return nullptr;
    }
    for (const KeyDef& def : *it) {
        if (def.key == key) {
            return &def;
        }
    }
    return nullptr;
}

QVariant Schema::defaultFor(const QString& group, const QString& key) const
{
    if (const KeyDef* def = findKey(group, key)) {
        return def->defaultValue;
    }
    return {};
}

QVector<ChoiceDef> Schema::choicesFor(const QString& group, const QString& key) const
{
    if (const KeyDef* def = findKey(group, key)) {
        return def->choices;
    }
    return {};
}

std::optional<KeyRange> Schema::rangeFor(const QString& group, const QString& key) const
{
    if (const KeyDef* def = findKey(group, key)) {
        return def->range();
    }
    return std::nullopt;
}

// ─── KeyDef and RangeValidator ───────────────────────────────────────────────

std::optional<KeyRange> KeyDef::range() const
{
    if (const auto* ranged = validator.target<RangeValidator>()) {
        return ranged->range();
    }
    return std::nullopt;
}

RangeValidator::RangeValidator(KeyRange range, Coerce coerce)
    : m_range(std::move(range))
    , m_coerce(std::move(coerce))
{
}

QVariant RangeValidator::operator()(const QVariant& value) const
{
    return m_coerce(value);
}

const KeyRange& RangeValidator::range() const
{
    return m_range;
}

RangeValidator clampDouble(double minimum, double maximum)
{
    return RangeValidator({minimum, maximum}, [minimum, maximum](const QVariant& v) -> QVariant {
        const double d = v.toDouble();
        // qBound on NaN is unspecified: every comparison with NaN is false, so
        // the result would depend on the argument order. NaN is not a value,
        // so it goes to the minimum.
        if (qIsNaN(d)) {
            return minimum;
        }
        return qBound(minimum, d, maximum);
    });
}

RangeValidator clampInt(int minimum, int maximum)
{
    return RangeValidator({minimum, maximum}, [minimum, maximum](const QVariant& v) -> QVariant {
        return qBound(minimum, v.toInt(), maximum);
    });
}

RangeValidator clampIntOrDefault(int minimum, int maximum, int fallback)
{
    return RangeValidator({minimum, maximum}, [minimum, maximum, fallback](const QVariant& v) -> QVariant {
        // Through toDouble, not toInt: toInt wraps a JSON number too large for
        // an int and still reports ok, and the wrapped value is often
        // negative, so it would clamp to the strictest setting.
        bool ok = false;
        const double raw = v.toDouble(&ok);
        if (!ok || qIsNaN(raw)) {
            return fallback;
        }
        if (raw <= static_cast<double>(minimum)) {
            return minimum;
        }
        if (raw >= static_cast<double>(maximum)) {
            return maximum;
        }
        return static_cast<int>(qRound(raw));
    });
}

// ─── MigrationRunner ─────────────────────────────────────────────────────────

MigrationRunner::MigrationRunner(const Schema& schema)
    : m_schema(schema)
    , m_orderedSteps(schema.migrations)
{
    // Refuse to run migrations when there's no version key to stamp. Without
    // it, readVersion() always reports 1, stampVersion() writes to root[""]
    // (an empty-string JSON key — silent data corruption), and every startup
    // re-runs the same v1→v2 step forever. Stores configured with an empty
    // versionKey deliberately skip version stamping, so migrations in the
    // same schema are a contradiction the caller must resolve. Clearing the
    // step list here lets the runner no-op safely instead of looping.
    if (m_schema.versionKey.isEmpty() && !m_orderedSteps.isEmpty()) {
        qCritical(
            "PhosphorConfig::MigrationRunner: schema declares %lld migration step(s) but has an empty versionKey "
            "— migrations cannot run without somewhere to stamp the target version. Schemas that need migrations "
            "must set versionKey; schemas that intentionally skip version stamping must not declare migrations.",
            static_cast<long long>(m_orderedSteps.size()));
        m_orderedSteps.clear();
        return;
    }

    // Sort once at construction so registration order doesn't matter and
    // runInMemory doesn't pay the sort cost on every call. Stable sort
    // preserves the relative order of any (illegal but possible) duplicate
    // fromVersion entries — the runner skips the second one anyway (after the
    // first bumps the version, the duplicate's fromVersion no longer matches,
    // or the target-reached break fires first when the bump hit the target).
    // Short-circuit on 0/1 steps (the common case: single-version or
    // freshly-introduced schema) to avoid spinning up a comparator.
    if (m_orderedSteps.size() > 1) {
        std::stable_sort(m_orderedSteps.begin(), m_orderedSteps.end(),
                         [](const MigrationStep& a, const MigrationStep& b) {
                             return a.fromVersion < b.fromVersion;
                         });
    }
}

int MigrationRunner::readVersion(const QJsonObject& root) const
{
    const int v = root.value(m_schema.versionKey).toInt(1);
    return v < 1 ? 1 : v;
}

bool MigrationRunner::hasPendingSteps(const QJsonObject& root) const
{
    const int v = readVersion(root);
    return v < m_schema.version
        && std::any_of(
               m_orderedSteps.cbegin(), m_orderedSteps.cend(),
               [v](const MigrationStep& s) {
                   return s.fromVersion == v && static_cast<bool>(s.migrate);
               });
}

void MigrationRunner::stampVersion(QJsonObject& root) const
{
    root[m_schema.versionKey] = m_schema.version;
}

void MigrationRunner::runInMemory(QJsonObject& root) const
{
    // m_orderedSteps is sorted at construction, so a schema that declares
    // {2,...} before {1,...} still runs v1→v2 first.
    int version = readVersion(root);
    for (const MigrationStep& step : m_orderedSteps) {
        if (version >= m_schema.version) {
            break; // Already at or past target; remaining steps are no-ops.
        }
        if (version != step.fromVersion) {
            continue;
        }
        if (!step.migrate) {
            qCritical("PhosphorConfig::MigrationRunner: step v%d has null migrate function — aborting chain",
                      step.fromVersion);
            return;
        }
        qInfo("PhosphorConfig::MigrationRunner: running migration v%d → v%d", step.fromVersion, step.fromVersion + 1);
        step.migrate(root);
        // Use readVersion() so a migration that stamps a string-typed value
        // (or accidentally clears the key) is reported as a bump mismatch
        // consistently with how the initial version is read.
        const int bumped = readVersion(root);
        if (bumped != step.fromVersion + 1) {
            qCritical("PhosphorConfig::MigrationRunner: step v%d did not bump '%s' to %d (got %d) — aborting chain",
                      step.fromVersion, qPrintable(m_schema.versionKey), step.fromVersion + 1, bumped);
            return;
        }
        version = bumped;
    }

    // Chain finished but we didn't reach the declared target version — the
    // schema is missing a step for some intermediate version. This is a
    // permanent stall: every startup will leave the user at the stalled
    // version with no recovery path until the schema gains the missing
    // step, so log at @c qCritical to surface it as actionable rather than
    // background noise.
    if (version < m_schema.version) {
        qCritical(
            "PhosphorConfig::MigrationRunner: chain exhausted at v%d but Schema::version is %d — no step found "
            "with fromVersion=%d. Persisted config will NOT reach the target schema version.",
            version, m_schema.version, version);
    }
}

bool MigrationRunner::runOnFile(const QString& jsonPath) const
{
    enum class FileRead {
        Skip,
        Ok,
        Error,
    };

    const auto readFile = [&](QJsonObject& outRoot) -> FileRead {
        if (!QFile::exists(jsonPath)) {
            return FileRead::Skip;
        }
        QFile f(jsonPath);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            qWarning("PhosphorConfig::MigrationRunner: failed to open %s for migration", qPrintable(jsonPath));
            return FileRead::Error;
        }
        const QByteArray bytes = f.readAll();
        f.close();
        if (bytes.trimmed().isEmpty()) {
            // A file holding only white space (a `touch`, or an editor that
            // emptied it in place) is left untouched here, like a missing file.
            return FileRead::Skip;
        }
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            qWarning("PhosphorConfig::MigrationRunner: invalid JSON in %s during migration", qPrintable(jsonPath));
            return FileRead::Error;
        }
        outRoot = doc.object();
        return FileRead::Ok;
    };

    // Fast path without taking the lock: missing, blank, and already-migrated
    // files return immediately without creating a sidecar lock file or
    // invoking any migration callback, keeping read-only directories working
    // when no migration is needed.
    QJsonObject probeRoot;
    switch (readFile(probeRoot)) {
    case FileRead::Skip:
        return true;
    case FileRead::Error:
        return false;
    case FileRead::Ok:
        break;
    }
    if (!hasPendingSteps(probeRoot)) {
        return true;
    }

    // Acquire the advisory file lock and re-read from disk so concurrent
    // writers and migrations serialize cleanly.
    const auto lock = PhosphorFsLoader::FileLock::acquire(jsonPath);
    if (!lock.isLocked()) {
        qWarning("PhosphorConfig::MigrationRunner: failed to acquire lock for %s", qPrintable(jsonPath));
        return false;
    }

    QJsonObject root;
    switch (readFile(root)) {
    case FileRead::Skip:
        return true;
    case FileRead::Error:
        return false;
    case FileRead::Ok:
        break;
    }
    if (!hasPendingSteps(root)) {
        return true;
    }
    const int oldVersion = readVersion(root);
    runInMemory(root);
    // Use readVersion (which clamps <1 to 1) for parity with the start-of-chain
    // read, so a migration that left the version key cleared is reported as
    // "no advance" instead of accidentally appearing to roll back to 0.
    const int newVersion = readVersion(root);

    if (newVersion == oldVersion) {
        return true;
    }

    if (!JsonBackend::writeJsonAtomically(jsonPath, root)) {
        qWarning("PhosphorConfig::MigrationRunner: failed to write migrated config to %s", qPrintable(jsonPath));
        return false;
    }
    qInfo("PhosphorConfig::MigrationRunner: schema migration v%d -> v%d complete", oldVersion, newVersion);
    return true;
}

} // namespace PhosphorConfig
