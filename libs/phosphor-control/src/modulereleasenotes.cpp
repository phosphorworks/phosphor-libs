// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ModuleReleaseNotes.h"

#include "PhosphorControl/ModuleHost.h"
#include "PhosphorControl/ModuleMetadata.h"
#include "modulemetadatakeys_p.h"

#include <PhosphorFsLoader/ReleaseNotes.h>
#include <PhosphorPaths/SuiteDirectories.h>

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QSet>
#include <QStandardPaths>
#include <QVariantMap>

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

namespace PhosphorControl {

namespace {

struct MergedEntry
{
    QString date;
    QString version;
    QString appName;
    QVariantMap data;
};

} // namespace

struct ModuleReleaseNotes::Private
{
    struct TrackedModule
    {
        QString moduleId;
        QString appName;
        QString appVersion;
        QString releaseFilePath;
        QString stateFilePath;
        QString issuesUrl;
        std::unique_ptr<PhosphorFsLoader::ReleaseNotesStore> store;
    };

    QPointer<ModuleHost> host;
    QStringList dataDirs;
    QString stateRoot;
    std::vector<TrackedModule> modules;
    QVariantList mergedReleases;
    QSet<QString> unseenModuleIds;
    int unseenAppCount = 0;
    bool failed = false;

    QString locateDataFile(const QString& relativePath) const
    {
        if (!ModuleMetadataKeys::isValidRelativeDataPath(relativePath)) {
            return {};
        }
        if (!dataDirs.isEmpty()) {
            for (const QString& dir : dataDirs) {
                const QString candidate = QDir(dir).filePath(relativePath);
                const QFileInfo info(candidate);
                if (info.exists() && info.isFile()) {
                    return candidate;
                }
            }
            return {};
        }
        return QStandardPaths::locate(QStandardPaths::GenericDataLocation, relativePath);
    }

    QString resolveStateFilePath(const QString& appDir) const
    {
        if (appDir.isEmpty()) {
            return {};
        }
        if (!stateRoot.isEmpty()) {
            const QString subdir = PhosphorPaths::appDataSubdirFor(appDir);
            if (subdir.isEmpty()) {
                return {};
            }
            return QDir(stateRoot).filePath(subdir + QStringLiteral("/whatsnew.json"));
        }
        const QString dir = PhosphorPaths::appStateDirFor(appDir);
        return dir.isEmpty() ? QString() : dir + QStringLiteral("/whatsnew.json");
    }

    void rebuildSnapshot(QVariantList* outReleases, QSet<QString>* outUnseenIds, int* outUnseenCount,
                         bool* outFailed) const
    {
        QList<MergedEntry> merged;
        QSet<QString> unseenIds;
        int unseenCount = 0;
        int loadedCount = 0;

        for (const TrackedModule& mod : modules) {
            if (!mod.store || mod.store->failed()) {
                continue;
            }
            ++loadedCount;
            if (mod.store->hasUnseen()) {
                unseenIds.insert(mod.moduleId);
                ++unseenCount;
            }
            const QVariantList items = mod.store->releases();
            for (const QVariant& item : items) {
                const QVariantMap map = item.toMap();
                MergedEntry entry;
                entry.date = map.value(QStringLiteral("date")).toString();
                entry.version = map.value(QStringLiteral("version")).toString();
                entry.appName = map.value(QStringLiteral("name")).toString();
                entry.data = map;
                merged.append(std::move(entry));
            }
        }

        std::stable_sort(merged.begin(), merged.end(), [](const MergedEntry& a, const MergedEntry& b) {
            if (a.date != b.date) {
                return a.date > b.date;
            }
            const int verCmp = PhosphorFsLoader::compareReleaseVersions(a.version, b.version);
            if (verCmp != 0) {
                return verCmp > 0;
            }
            const int ciCmp = QString::compare(a.appName, b.appName, Qt::CaseInsensitive);
            if (ciCmp != 0) {
                return ciCmp < 0;
            }
            return a.appName < b.appName;
        });

        QVariantList result;
        result.reserve(merged.size());
        for (MergedEntry& entry : merged) {
            result.append(std::move(entry.data));
        }

        *outReleases = std::move(result);
        *outUnseenIds = std::move(unseenIds);
        *outUnseenCount = unseenCount;
        *outFailed = !modules.empty() && loadedCount == 0;
    }

    void syncFromHost(bool emitSignals, ModuleReleaseNotes* owner)
    {
        std::map<QString, TrackedModule> previous;
        for (TrackedModule& mod : modules) {
            QString key = mod.moduleId;
            previous.emplace(std::move(key), std::move(mod));
        }
        modules.clear();

        if (host) {
            const QStringList ids = host->moduleIds();
            for (const QString& moduleId : ids) {
                const std::optional<ModuleMetadata> meta = host->metadata(moduleId);
                if (!meta) {
                    continue;
                }
                const std::optional<ReleaseNotesSource> registered = host->releaseNotes(moduleId);
                if (!registered && meta->appDirectory.isEmpty() && meta->releaseNotes.isEmpty()) {
                    continue;
                }

                const QString effectiveAppDir =
                    (registered && !registered->appDirectory.isEmpty()) ? registered->appDirectory : meta->appDirectory;
                const QString effectiveVersion =
                    (registered && !registered->appVersion.isEmpty()) ? registered->appVersion : meta->version;
                const QString effectiveName =
                    (registered && !registered->appName.isEmpty()) ? registered->appName : meta->displayAppName();
                const QString rawIssuesUrl =
                    (registered && !registered->issuesUrl.isEmpty()) ? registered->issuesUrl : meta->issuesUrl;

                QString releaseFilePath;
                if (registered && !registered->releaseFilePath.isEmpty()) {
                    const QString& path = registered->releaseFilePath;
                    if (!ModuleMetadataKeys::isValidReleaseNotesPath(path)) {
                        continue;
                    }
                    if (path.startsWith(QLatin1String("qrc:/"))) {
                        releaseFilePath = path.mid(3);
                    } else if (path.startsWith(QLatin1String(":/")) || QDir::isAbsolutePath(path)) {
                        releaseFilePath = path;
                    } else {
                        releaseFilePath = locateDataFile(path);
                    }
                } else {
                    QString relativePath;
                    if (!meta->releaseNotes.isEmpty()) {
                        if (!ModuleMetadataKeys::isValidRelativeDataPath(meta->releaseNotes)) {
                            continue;
                        }
                        relativePath = meta->releaseNotes;
                    } else {
                        const QString subdir = PhosphorPaths::appDataSubdirFor(effectiveAppDir);
                        if (subdir.isEmpty()) {
                            continue;
                        }
                        relativePath = subdir + QStringLiteral("/whatsnew.json");
                    }
                    releaseFilePath = locateDataFile(relativePath);
                }

                const QString stateFilePath =
                    (registered && !registered->stateFilePath.isEmpty()
                     && ModuleMetadataKeys::isValidReleaseNotesStatePath(registered->stateFilePath))
                    ? registered->stateFilePath
                    : resolveStateFilePath(effectiveAppDir);
                const QString validIssuesUrl =
                    ModuleMetadataKeys::isValidIssuesUrl(rawIssuesUrl) ? rawIssuesUrl : QString();

                auto prevIt = previous.find(moduleId);
                if (prevIt != previous.end() && prevIt->second.releaseFilePath == releaseFilePath
                    && prevIt->second.stateFilePath == stateFilePath && prevIt->second.appVersion == effectiveVersion
                    && prevIt->second.appName == effectiveName && prevIt->second.issuesUrl == validIssuesUrl
                    && prevIt->second.store && !prevIt->second.store->failed()) {
                    prevIt->second.store->reloadState();
                    modules.push_back(std::move(prevIt->second));
                    previous.erase(prevIt);
                    continue;
                }

                TrackedModule tracked;
                tracked.moduleId = moduleId;
                tracked.appName = effectiveName;
                tracked.appVersion = effectiveVersion;
                tracked.releaseFilePath = releaseFilePath;
                tracked.stateFilePath = stateFilePath;
                tracked.issuesUrl = validIssuesUrl;
                tracked.store =
                    std::make_unique<PhosphorFsLoader::ReleaseNotesStore>(PhosphorFsLoader::ReleaseNotesStoreOptions{
                        .stateFilePath = stateFilePath,
                        .releaseFilePath = releaseFilePath,
                        .appVersion = effectiveVersion,
                        .appName = effectiveName,
                    });
                modules.push_back(std::move(tracked));
            }
        }

        commitSnapshot(emitSignals, owner);
    }

    void commitSnapshot(bool emitSignals, ModuleReleaseNotes* owner)
    {
        QVariantList nextReleases;
        QSet<QString> nextUnseenIds;
        int nextUnseenCount = 0;
        bool nextFailed = false;
        rebuildSnapshot(&nextReleases, &nextUnseenIds, &nextUnseenCount, &nextFailed);

        const bool releasesDidChange = (nextReleases != mergedReleases) || (nextFailed != failed);
        const bool unseenDidChange = (nextUnseenCount != unseenAppCount) || (nextUnseenIds != unseenModuleIds);

        mergedReleases = std::move(nextReleases);
        unseenModuleIds = std::move(nextUnseenIds);
        unseenAppCount = nextUnseenCount;
        failed = nextFailed;

        if (emitSignals) {
            const QPointer<ModuleReleaseNotes> guard(owner);
            if (releasesDidChange) {
                Q_EMIT owner->releasesChanged();
            }
            if (unseenDidChange && guard) {
                Q_EMIT owner->unseenChanged();
            }
        }
    }
};

ModuleReleaseNotes::ModuleReleaseNotes(ModuleHost* host, QObject* parent)
    : ModuleReleaseNotes(host, {}, {}, parent)
{
}

ModuleReleaseNotes::ModuleReleaseNotes(ModuleHost* host, QStringList dataDirs, QString stateRoot, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->host = host;
    d->dataDirs = std::move(dataDirs);
    d->stateRoot = std::move(stateRoot);

    if (host) {
        connect(host, &ModuleHost::modulesChanged, this, &ModuleReleaseNotes::refresh);
        connect(host, &ModuleHost::moduleStateChanged, this, &ModuleReleaseNotes::refresh);
        connect(host, &ModuleHost::releaseNotesChanged, this, &ModuleReleaseNotes::refresh);
        connect(host, &QObject::destroyed, this, [this]() {
            d->host = nullptr;
            d->syncFromHost(true, this);
        });
    }

    d->syncFromHost(false, this);
}

ModuleReleaseNotes::~ModuleReleaseNotes() = default;

QVariantList ModuleReleaseNotes::releases() const
{
    return d->mergedReleases;
}

int ModuleReleaseNotes::unseenAppCount() const
{
    return d->unseenAppCount;
}

bool ModuleReleaseNotes::hasUnseen() const
{
    return d->unseenAppCount > 0;
}

bool ModuleReleaseNotes::failed() const
{
    return d->failed;
}

bool ModuleReleaseNotes::isModuleUnseen(const QString& moduleId) const
{
    return d->unseenModuleIds.contains(moduleId);
}

QUrl ModuleReleaseNotes::issueUrl(const QString& number, const QString& appName) const
{
    if (appName.isEmpty()) {
        return {};
    }
    QStringView digits(number);
    if (digits.startsWith(u'#')) {
        digits = digits.sliced(1);
    }
    if (digits.isEmpty()) {
        return {};
    }
    for (const QChar ch : digits) {
        if (ch.unicode() < u'0' || ch.unicode() > u'9') {
            return {};
        }
    }

    for (const Private::TrackedModule& mod : d->modules) {
        if (mod.appName != appName || mod.issuesUrl.isEmpty()) {
            continue;
        }
        QUrl url;
        if (!ModuleMetadataKeys::isValidIssuesUrl(mod.issuesUrl, &url)) {
            return {};
        }
        QString path = url.path(QUrl::FullyEncoded);
        if (!path.endsWith(QLatin1Char('/'))) {
            path.append(QLatin1Char('/'));
        }
        path.append(digits);
        url.setPath(path, QUrl::StrictMode);
        return url.isValid() && url.scheme() == QLatin1String("https") ? url : QUrl();
    }
    return {};
}

void ModuleReleaseNotes::markAllSeen()
{
    for (Private::TrackedModule& mod : d->modules) {
        if (mod.store && !mod.store->failed()) {
            mod.store->markSeen();
        }
    }
    d->commitSnapshot(true, this);
}

void ModuleReleaseNotes::prepareForOpen()
{
    const QVariantList prevReleases = d->mergedReleases;
    const bool prevFailed = d->failed;
    const int prevUnseenCount = d->unseenAppCount;
    const QSet<QString> prevUnseenIds = d->unseenModuleIds;

    // Sync from disk without emitting yet so mergedReleases keeps current
    // unseen markers for the dialog while unseenAppCount and unseenModuleIds
    // are cleared in one atomic transition.
    d->syncFromHost(false, this);

    for (Private::TrackedModule& mod : d->modules) {
        if (mod.store && !mod.store->failed()) {
            mod.store->markSeen();
        }
    }
    d->unseenAppCount = 0;
    d->unseenModuleIds.clear();

    const bool releasesDidChange = (d->mergedReleases != prevReleases) || (d->failed != prevFailed);
    const bool unseenDidChange = (prevUnseenCount != 0) || !prevUnseenIds.isEmpty();

    const QPointer<ModuleReleaseNotes> guard(this);
    if (releasesDidChange) {
        Q_EMIT releasesChanged();
    }
    if (unseenDidChange && guard) {
        Q_EMIT unseenChanged();
    }
}

void ModuleReleaseNotes::refresh()
{
    d->syncFromHost(true, this);
}

} // namespace PhosphorControl
