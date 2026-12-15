// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurface/DecorationSurfaceRegistry.h>

#include <QLoggingCategory>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QSet>
#include <QStringView>
#include <QWriteLocker>

#include <algorithm>

namespace PhosphorSurfaceShaders {

namespace {

Q_LOGGING_CATEGORY(lcDecorationSurfaces, "phosphorsurfaceshaders.decorationsurfaces")

/// The table of the process and the lookups derived from it. The lookups are
/// rebuilt on each registration, which happens a few times at startup, so a
/// query is one set lookup or a short prefix scan under a read lock.
struct Table
{
    QList<DecorationSurface> rows;
    QStringList supportedList;
    QSet<QString> supported;
    /// Root paths of baseline-isolated and open subtrees (without trailing dot).
    QStringList isolatedRoots;
    QStringList openRoots;

    void rebuild()
    {
        supportedList.clear();
        supported.clear();
        isolatedRoots.clear();
        openRoots.clear();
        for (const DecorationSurface& row : std::as_const(rows)) {
            for (QString cursor = row.path; !cursor.isEmpty(); cursor = decorationParentPath(cursor)) {
                if (!supported.contains(cursor)) {
                    supported.insert(cursor);
                    supportedList.append(cursor);
                }
            }
            if (row.baselineIsolated) {
                isolatedRoots.append(row.path);
            }
            if (row.openSubtree) {
                openRoots.append(row.path);
            }
        }
    }
};

QReadWriteLock& tableLock()
{
    static QReadWriteLock lock;
    return lock;
}

Table& table()
{
    static Table t = [] {
        Table out;
        out.rows = builtInDecorationSurfaces();
        out.rebuild();
        return out;
    }();
    return t;
}

bool isDotPath(QStringView path)
{
    if (path.isEmpty() || path.front() == QLatin1Char('.') || path.back() == QLatin1Char('.')) {
        return false;
    }
    for (qsizetype i = 1; i < path.size(); ++i) {
        if (path.at(i) == QLatin1Char('.') && path.at(i - 1) == QLatin1Char('.')) {
            return false;
        }
    }
    return true;
}

/// True when @p path equals a root in @p roots or sits below it on a dot
/// boundary (so `shellfish` does not match `shell`). Zero allocations.
bool matchesAnySubtree(QStringView path, const QStringList& roots)
{
    for (const QString& root : roots) {
        if (path.startsWith(root) && (path.size() == root.size() || path.at(root.size()) == QLatin1Char('.'))) {
            return true;
        }
    }
    return false;
}

/// True when @p path sits strictly below a root in @p roots on a dot boundary.
/// Zero allocations.
bool isStrictDescendantOfAny(QStringView path, const QStringList& roots)
{
    for (const QString& root : roots) {
        if (path.size() > root.size() && path.startsWith(root) && path.at(root.size()) == QLatin1Char('.')) {
            return true;
        }
    }
    return false;
}

} // namespace

QList<DecorationSurface> builtInDecorationSurfaces()
{
    return {
        {decorationShellRootPath(), /*baselineIsolated=*/true, /*openSubtree=*/false},
        {decorationPointerPath(), /*baselineIsolated=*/true, /*openSubtree=*/false},
    };
}

void registerDecorationSurfaces(const QList<DecorationSurface>& surfaces)
{
    QWriteLocker locker(&tableLock());
    Table& t = table();
    bool changed = false;
    for (const DecorationSurface& row : surfaces) {
        if (!isDotPath(row.path)) {
            qCWarning(lcDecorationSurfaces)
                << "Ignoring a decoration surface whose path is not a dot path:" << row.path;
            continue;
        }
        auto it = std::find_if(t.rows.begin(), t.rows.end(), [&](const DecorationSurface& r) {
            return r.path == row.path;
        });
        if (it == t.rows.end()) {
            t.rows.append(row);
            changed = true;
            continue;
        }
        const DecorationSurface merged{it->path, it->baselineIsolated || row.baselineIsolated,
                                       it->openSubtree || row.openSubtree};
        if (!(merged == *it)) {
            *it = merged;
            changed = true;
        }
    }
    if (changed) {
        t.rebuild();
    }
}

QList<DecorationSurface> registeredDecorationSurfaces()
{
    QReadLocker locker(&tableLock());
    return table().rows;
}

void resetDecorationSurfaces()
{
    QWriteLocker locker(&tableLock());
    Table& t = table();
    t.rows = builtInDecorationSurfaces();
    t.rebuild();
}

QStringList decorationSupportedSurfacePaths()
{
    QReadLocker locker(&tableLock());
    return table().supportedList;
}

bool decorationSurfaceSupported(const QString& path)
{
    if (path.isEmpty()) {
        return false;
    }
    QReadLocker locker(&tableLock());
    const Table& t = table();
    return t.supported.contains(path) || isStrictDescendantOfAny(path, t.openRoots);
}

bool decorationPathIsBaselineIsolated(const QString& path)
{
    if (path.isEmpty()) {
        return false;
    }
    QReadLocker locker(&tableLock());
    const Table& t = table();
    return matchesAnySubtree(path, t.isolatedRoots);
}

} // namespace PhosphorSurfaceShaders
