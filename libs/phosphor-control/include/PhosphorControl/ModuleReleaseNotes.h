// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

#include <memory>

namespace PhosphorControl {

class ModuleHost;

/// Release notes source registered by a control module at prepare or load time
/// (ModulePrepareContext::registerReleaseNotes / ModuleContext::registerReleaseNotes).
struct PHOSPHORCONTROL_EXPORT ReleaseNotesSource
{
    /// Path to the release notes JSON file: a Qt resource path (`:/...` or
    /// `qrc:/...`), a clean absolute path, or a safe relative path under XDG
    /// data roots.
    QString releaseFilePath;
    /// Optional app directory name under `phosphor-works/` used to locate the
    /// per-app seen state file. Empty falls back to metadata `appDirectory`.
    QString appDirectory;
    /// Optional SemVer string used to clamp unreleased entries. Empty falls
    /// back to metadata `version`.
    QString appVersion;
    /// Optional `https://` base URL for issue links. Empty falls back to
    /// metadata `issuesUrl`.
    QString issuesUrl;
    /// Optional display name shown on release entries. Empty falls back to
    /// ModuleMetadata::displayAppName().
    QString appName;
    /// Optional explicit absolute path to the per-app seen state file. When
    /// set, overrides the default path derived from `appDirectory`.
    QString stateFilePath;

    bool operator==(const ReleaseNotesSource&) const = default;
};

/// Aggregates release notes across every control module hosted by a ModuleHost.
///
/// Reads ModuleHost::moduleIds(), ModuleHost::metadata(), and any runtime
/// ReleaseNotesSource registered through ModuleHost::releaseNotes(). It never
/// calls ModuleHost::loadModule(), so inspecting release notes or unseen badges
/// never loads any unloaded plugin binary.
///
/// Each module declaring `AppDirectory`, `ReleaseNotes`, or a runtime
/// ReleaseNotesSource resolves its release notes file and shares its per-app
/// seen state file (by default
/// `<XDG_STATE_HOME>/phosphor-works/<AppDirectory>/whatsnew.json`).
class PHOSPHORCONTROL_EXPORT ModuleReleaseNotes : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList releases READ releases NOTIFY releasesChanged)
    Q_PROPERTY(int unseenAppCount READ unseenAppCount NOTIFY unseenChanged)
    Q_PROPERTY(bool hasUnseen READ hasUnseen NOTIFY unseenChanged)
    Q_PROPERTY(bool failed READ failed NOTIFY releasesChanged)

public:
    explicit ModuleReleaseNotes(ModuleHost* host, QObject* parent = nullptr);

    /// Constructor with explicit XDG data search directories and state root
    /// directory overrides, for deterministic tests. Empty values fall back to
    /// the standard XDG paths.
    ModuleReleaseNotes(ModuleHost* host, QStringList dataDirs, QString stateRoot, QObject* parent = nullptr);
    ~ModuleReleaseNotes() override;

    /// Merged release entries across all tracked modules, sorted by date
    /// descending, then QVersionNumber descending, then app name ascending.
    /// Each entry carries `"name"` set to the module's display name.
    [[nodiscard]] QVariantList releases() const;

    /// Count of tracked modules that currently have at least one unseen release.
    [[nodiscard]] int unseenAppCount() const;

    /// True when at least one tracked module has an unseen release.
    [[nodiscard]] bool hasUnseen() const;

    /// True when at least one module declared release notes and every declared
    /// module failed to load its release notes file.
    [[nodiscard]] bool failed() const;

    /// True when @p moduleId is tracked and has at least one unseen release.
    Q_INVOKABLE bool isModuleUnseen(const QString& moduleId) const;

    /// Builds a validated `https://` issue URL for @p number (ASCII digits with
    /// an optional single leading `#`) and @p appName. Returns an invalid QUrl
    /// when @p number is malformed, @p appName is unknown, or the module has no
    /// valid `https://` issues URL.
    Q_INVOKABLE QUrl issueUrl(const QString& number, const QString& appName) const;

    /// Marks every tracked module's release notes as seen, persisting each app's
    /// shared state file and emitting unseenChanged() and releasesChanged() as
    /// needed.
    Q_INVOKABLE void markAllSeen();

    /// Reloads state from disk, snapshots `releases` with current unseen
    /// markers preserved for viewing in a dialog, and marks all tracked
    /// modules seen on disk so `unseenAppCount` and `hasUnseen` clear at once.
    Q_INVOKABLE void prepareForOpen();

    /// Re-scans ModuleHost metadata and reloads every tracked module's state
    /// file from disk without overwriting unchanged files.
    Q_INVOKABLE void refresh();

Q_SIGNALS:
    void releasesChanged();
    void unseenChanged();

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorControl
