// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorFsLoader/phosphorfsloader_export.h>

#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantList>

class QLoggingCategory;

namespace PhosphorFsLoader {

/// One prose block shown above a release's highlights.
struct ReleaseNoteBlock
{
    /// Either `"announcement"` or `"note"`.
    QString kind;
    /// Optional heading above the paragraphs.
    QString title;
    QStringList paragraphs;
};

/// One parsed release from a validated `whatsnew.json` file.
struct ReleaseEntry
{
    QString version;
    QString date;
    /// Announcements first, then plain notes, keeping source order within each kind.
    QList<ReleaseNoteBlock> notes;
    QStringList highlights;
};

/// Result of loadReleaseNotes().
struct ReleaseNotesLoadResult
{
    /// Validated releases, clamped to the running app version and sorted newest first.
    QList<ReleaseEntry> releases;
    /// True when the file was missing, unreadable, invalid JSON or schema-invalid.
    bool failed = false;
};

/// Configuration for ReleaseNotesStore.
struct ReleaseNotesStoreOptions
{
    /// Path to the shared per-app state file (for example `<XDG_STATE_HOME>/phosphor-works/<app>/whatsnew.json`).
    QString stateFilePath = {};
    /// Path or Qt resource (`:/...`) to the app's `whatsnew.json` file.
    QString releaseFilePath = {};
    /// Running app version used to clamp unreleased entries. Empty disables clamping.
    QString appVersion = {};
    /// Optional app display name attached as `"name"` on each formatted release map.
    QString appName = {};
    /// Optional version from a legacy store used to seed state when @c stateFilePath does not exist yet.
    QString legacySeedVersion = {};
    /// Optional logging category for diagnostics. Null uses the library's default category.
    const QLoggingCategory* category = nullptr;
};

/// Returns true when @p text is a valid version string: one or more dot-separated
/// non-negative integers with optional SemVer 2.0.0 `-prerelease` and `+build`
/// suffixes and no whitespace.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT bool isValidReleaseVersion(QStringView text);

/// Compares @p lhs and @p rhs using SemVer 2.0.0 precedence: numeric core via
/// QVersionNumber, then pre-release identifiers (a final release outranks any
/// pre-release of the same core, numeric identifiers compare numerically and sort
/// below alphanumeric ones), ignoring `+build` metadata. Invalid versions sort
/// below valid ones and equal to each other.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT int compareReleaseVersions(QStringView lhs, QStringView rhs);

/// Loads and validates a `whatsnew.json` file or Qt resource against the embedded
/// `:/phosphor/schemas/whatsnew.schema.json` schema.
///
/// Entries newer than @p appVersion under SemVer 2.0.0 precedence are omitted when
/// @p appVersion is a valid version string. Fails closed on missing, unreadable,
/// oversized, malformed JSON or schema-invalid input.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT ReleaseNotesLoadResult
loadReleaseNotes(const QString& filePath, const QString& appVersion = {}, const QLoggingCategory* category = nullptr);

/// Formats parsed release entries for the shared release notes view:
/// `{ version, date, highlights, notes?, unseen, name? }`.
///
/// @c unseen is true only when @p baselineSeenVersion parses as a valid version and the
/// release version is strictly newer than it.
[[nodiscard]] PHOSPHORFSLOADER_EXPORT QVariantList releaseNotesToVariantList(const QList<ReleaseEntry>& releases,
                                                                             const QString& baselineSeenVersion,
                                                                             const QString& appName = {});

/// Loads an app's release notes and tracks its seen and notified versions in a shared
/// JSON state file (`{"lastSeenVersion":"...","lastNotifiedVersion":"..."}`).
///
/// On a first install (no state file yet), the store seeds both versions from
/// @c legacySeedVersion when valid, or from latestVersion() so a fresh install shows no
/// unseen badge or update toast. On an upgrade from an older recorded version,
/// takeStartupToast() returns the newest version once, and hasUnseen() stays true until
/// markSeen() runs or reloadState() observes a newer state written by another process.
class PHOSPHORFSLOADER_EXPORT ReleaseNotesStore : public QObject
{
    Q_OBJECT

public:
    explicit ReleaseNotesStore(ReleaseNotesStoreOptions options, QObject* parent = nullptr);
    ~ReleaseNotesStore() override;

    /// True when the release notes file could not be loaded or validated.
    [[nodiscard]] bool failed() const;

    /// Newest version in the clamped release list, or empty when none loaded.
    [[nodiscard]] QString latestVersion() const;

    /// Last version recorded as seen by the user.
    [[nodiscard]] QString lastSeenVersion() const;

    /// Last version for which a startup update notification was issued.
    [[nodiscard]] QString lastNotifiedVersion() const;

    /// True when latestVersion() is strictly newer than lastSeenVersion().
    [[nodiscard]] bool hasUnseen() const;

    /// Number of clamped releases strictly newer than lastSeenVersion().
    [[nodiscard]] int unseenCount() const;

    /// Parsed, clamped and sorted release entries.
    [[nodiscard]] const QList<ReleaseEntry>& entries() const;

    /// Releases formatted for the shared release notes view against lastSeenVersion().
    [[nodiscard]] QVariantList releases() const;

    /// Releases formatted for the shared release notes view against @p baselineSeenVersion.
    [[nodiscard]] QVariantList releasesSince(const QString& baselineSeenVersion) const;

    /// Returns latestVersion() once when an unseen release has not yet been notified,
    /// persisting lastNotifiedVersion. Returns empty when no notification should show.
    [[nodiscard]] QString takeStartupToast();

    /// Marks latestVersion() as both seen and notified, persists the state file and
    /// emits unseenChanged() if unseen status changed.
    void markSeen();

    /// Re-reads the state file from disk without overwriting it, and emits
    /// unseenChanged() when unseen status or count changed.
    void reloadState();

Q_SIGNALS:
    void unseenChanged();

private:
    void loadState(const QString& legacySeedVersion);
    bool saveState() const;
    const QLoggingCategory& logCategory() const;

    QString m_stateFilePath;
    QString m_appName;
    const QLoggingCategory* m_category = nullptr;
    QList<ReleaseEntry> m_entries;
    QString m_lastSeenVersion;
    QString m_lastNotifiedVersion;
    bool m_failed = false;
};

} // namespace PhosphorFsLoader
