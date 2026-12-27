// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorPaths/phosphorpaths_export.h>

#include <QList>
#include <QString>

#include <utility>

namespace PhosphorPaths {

/// Move every file under @p from into the same place under @p to, then remove
/// what is left empty of @p from. A file that already exists under @p to stays
/// as it is, and so does its source. A rename where the two share a
/// filesystem, a copy and delete otherwise. Nothing happens when @p from is
/// not a directory.
/// A symbolic link moves as a link, also one to a directory. It points to the
/// same target afterwards, or to the moved one when that is under @p from.
///
/// Returns false when a file could not move. It is then still in @p from.
///
/// For an app's one-time move of a tree it kept somewhere else before into its
/// place under `phosphor-works`: run it once, when the new place has nothing
/// yet, and never read the old place again.
PHOSPHORPATHS_EXPORT bool moveTreeContents(const QString& from, const QString& to);

/// The same, but the file @p last (relative to @p from) moves after all others,
/// and only when each of them moved. For a file whose existence in the new
/// place tells the app that the move is complete: while it is still in
/// @p from, the app runs the move again.
///
/// @p others are the other trees that the app moves in the same run, each as its
/// old and its new absolute path. A link into one of them points to the new path.
PHOSPHORPATHS_EXPORT bool moveTreeContents(const QString& from, const QString& to, const QString& last,
                                           const QList<std::pair<QString, QString>>& others = {});

} // namespace PhosphorPaths
