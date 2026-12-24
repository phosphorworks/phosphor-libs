// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorconfig_export.h"

#include <PhosphorConfig/Schema.h>

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace PhosphorConfig {

/// Executes a @c Schema's migration chain against a JSON document.
///
/// Typical use: call @c runOnFile() once at startup, before opening a
/// @c JsonBackend against the same path. The runner is idempotent — if the
/// on-disk version already matches @c Schema::version it returns without
/// rewriting the file.
class PHOSPHORCONFIG_EXPORT MigrationRunner
{
public:
    explicit MigrationRunner(const Schema& schema);

    /// Forbid construction from a temporary @c Schema — the runner stores
    /// a const reference, which would dangle the moment the temporary
    /// expires. Callers must own the schema for the runner's full lifetime.
    explicit MigrationRunner(Schema&&) = delete;

    /// Apply the full migration chain in memory. Steps whose
    /// @c fromVersion matches the current @c Schema::versionKey are
    /// invoked in declared order; each step MUST bump the version by one.
    /// On a bump mismatch the chain aborts and an error is logged.
    void runInMemory(QJsonObject& root) const;

    /// Read the file at @p jsonPath, run the chain, and, if the version
    /// advanced, atomically write the result back. Returns @c true on
    /// success, when nothing needs to migrate, or on a fresh install (a file
    /// that does not exist or holds only white space, which @c JsonBackend
    /// reads as an empty document). Neither is rewritten. Returns @c false on
    /// open, parse, lock, or write errors.
    ///
    /// Probes the file unlocked first so missing, blank, and already-migrated
    /// files work in read-only directories without creating a lock file. When
    /// a migration step applies, acquires an advisory file lock on @p jsonPath,
    /// re-reads the file, runs the chain, and writes atomically so
    /// concurrent writers cannot lose edits.
    bool runOnFile(const QString& jsonPath) const;

    /// Current version persisted in @p root, or 1 if unset / invalid.
    int readVersion(const QJsonObject& root) const;

    /// True when @p root is below @c Schema::version and a non-null migration
    /// step is registered for its current version. Read-only and invokes no
    /// migration callbacks.
    bool hasPendingSteps(const QJsonObject& root) const;

    /// Stamp @p root with the schema's current version.
    void stampVersion(QJsonObject& root) const;

private:
    const Schema& m_schema;
    /// Sorted-by-fromVersion copy of m_schema.migrations, computed once at
    /// construction so runInMemory doesn't pay the sort cost on every call.
    QVector<MigrationStep> m_orderedSteps;
};

} // namespace PhosphorConfig
