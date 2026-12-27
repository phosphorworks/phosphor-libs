// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPaths/TreeMove.h>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace PhosphorPaths {

namespace {

using TreeMoves = QList<std::pair<QString, QString>>;

/// The real path of @p path. A directory can be away already, after a move.
QString resolved(const QString& path)
{
    const QFileInfo info(path);
    const QString real = info.canonicalFilePath();
    return real.isEmpty() ? QDir(resolved(info.path())).filePath(info.fileName()) : real;
}

/// The text of @p link after the move of the tree @p root. A target in the tree
/// moves too, so the link names it from its own directory. A target in a tree of
/// @p others gets its new path. Each other target stays where it is, so the link
/// names its absolute path. Call it before anything of @p root moves, because it
/// follows the directories as they are.
QString textAfterMove(const QFileInfo& link, const QString& root, const TreeMoves& others)
{
    const auto isIn = [](const QString& path, const QString& tree) {
        return path == tree || path.startsWith(tree + QLatin1Char('/'));
    };
    const QString tree = resolved(root);
    const QString directory = resolved(link.path());
    const QString text = link.readSymLink();
    const bool isAbsolute = QDir::isAbsolutePath(text);
    // Follows the text as the system does. Inside the tree, a link on the way keeps its name, because it moves too.
    QString goal = isAbsolute ? QStringLiteral("/") : directory;
    for (const QString& part : text.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String("..")) {
            goal = QFileInfo(resolved(goal)).path();
        } else if (part != QLatin1String(".")) {
            goal = QDir(isIn(goal, tree) ? goal : resolved(goal)).filePath(part);
        }
    }
    if (isIn(goal, tree)) {
        return QDir(directory).relativeFilePath(goal);
    }
    for (const auto& [from, to] : others) {
        const QString oldTree = resolved(from);
        if (isIn(goal, oldTree)) {
            return to + goal.mid(oldTree.size());
        }
    }
    return isAbsolute ? text : goal;
}

/// @p link is the new text when @p file is a symbolic link, or empty.
bool moveFile(const QString& file, const QString& target, const QString& link)
{
    // A link to a target that is away counts as a file of the new place too.
    if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
        return true;
    }
    QDir().mkpath(QFileInfo(target).absolutePath());
    if (!link.isEmpty()) {
        // Not a rename: it refuses a link whose target is away, and it can copy the target in the place of the link.
        return QFile::link(link, target) && QFile::remove(file);
    }
    if (QFile::rename(file, target)) {
        return true;
    }
    if (!QFile::copy(file, target)) {
        return false;
    }
    QFile::remove(file);
    return true;
}

} // namespace

bool moveTreeContents(const QString& from, const QString& to)
{
    return moveTreeContents(from, to, QString());
}

bool moveTreeContents(const QString& from, const QString& to, const QString& last, const TreeMoves& others)
{
    if (from.isEmpty() || !QFileInfo(from).isDir()) {
        return true;
    }
    const QDir source(from);
    // System lists a link whose target is away, for example because it moved before a stop. Dirs lists a link to a
    // directory, and the iterator does not go into it.
    QDirIterator files(from, QDir::Files | QDir::Dirs | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot,
                       QDirIterator::Subdirectories);
    QStringList names;
    QHash<QString, QString> links;
    while (files.hasNext()) {
        const QFileInfo info(files.next());
        if (info.isFile() || info.isSymLink()) {
            const QString name = source.relativeFilePath(info.filePath());
            names.append(name);
            if (info.isSymLink()) {
                links.insert(name, textAfterMove(info, from, others));
            }
        }
    }
    const bool hasLast = names.removeOne(last);
    bool isComplete = true;
    for (const QString& name : std::as_const(names)) {
        isComplete = moveFile(source.filePath(name), to + QLatin1Char('/') + name, links.value(name)) && isComplete;
    }
    if (hasLast) {
        isComplete = isComplete && moveFile(source.filePath(last), to + QLatin1Char('/') + last, links.value(last));
    }
    // Empty directories, deepest first; a directory something stayed in
    // refuses to go.
    QDirIterator dirs(from, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    QStringList found;
    while (dirs.hasNext()) {
        found.append(dirs.next());
    }
    std::sort(found.begin(), found.end(), [](const QString& a, const QString& b) {
        return a.size() > b.size();
    });
    for (const QString& dir : std::as_const(found)) {
        QDir().rmdir(dir);
    }
    QDir().rmdir(from);
    return isComplete;
}

} // namespace PhosphorPaths
