// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorRegistry/phosphorregistry_export.h>

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QVersionNumber>

#include <optional>

namespace PhosphorRegistry {

/// The ELF note that each shared Phosphor library carries, which names its
/// repository, version and public-header ABI digest (phosphor_install_targets
/// in PhosphorSuite.cmake writes it).
inline constexpr const char RepositoryNoteOwner[] = "phosphor-works";
inline constexpr quint32 RepositoryNoteType = 1;

/// The key of the ABI stamp in the metadata of a seam plugin (written by
/// phosphor_stamp_seam_plugin in PhosphorSuite.cmake): a list with one
/// "<repository> <major>.<minor>+<digest>" (or "<repository> <major>.<minor>"
/// for a library without a digest) for each repository of the Phosphor
/// libraries in the plugin's link closure.
inline constexpr const char AbiStampKey[] = "Abi";

/// Length of the public-header SHA-256 ABI digest in lowercase hex characters
/// (64 bits).
inline constexpr qsizetype AbiDigestLength = 16;

/// A repository of the Phosphor libraries, at one version and public-header ABI.
struct PHOSPHORREGISTRY_EXPORT RepositoryVersion
{
    /// The name of the repository's root project(), such as `PhosphorLibs`.
    QString repository;
    QVersionNumber version;
    /// The loaded library the version was read from. Empty in a stamp.
    QString library;
    /// 16 lowercase hex characters of the repository's public-header SHA-256
    /// digest. Empty when the note or stamp carries no digest.
    QString digest = {};

    bool operator==(const RepositoryVersion&) const = default;
};

/// Every Phosphor library loaded in this process, read from the repository
/// note of each loaded object, in load order. A library whose note is
/// malformed is left out. Libraries built as static archives have no note:
/// their code is a private copy, which no plugin can bind to.
[[nodiscard]] PHOSPHORREGISTRY_EXPORT QList<RepositoryVersion> loadedRepositories();

/// The ABI stamp in @p pluginMetaData, the whole metadata of a plugin as
/// QPluginLoader::metaData() gives it. std::nullopt when it has no stamp or
/// the stamp is malformed, with the reason in @p error. Each entry has a
/// version of exactly two parts, major and minor, with an optional
/// "+<digest>" of AbiDigestLength lowercase hex characters.
[[nodiscard]] PHOSPHORREGISTRY_EXPORT std::optional<QList<RepositoryVersion>>
parseAbiStamp(const QJsonObject& pluginMetaData, QString* error = nullptr);

/// Why a plugin with the ABI stamp @p stamp must not load into a process that
/// has @p loaded: the first stamped repository that is loaded at another
/// major.minor or another public-header digest (including when only one side
/// carries a digest). An empty string when the plugin fits.
///
/// A stamped repository that this process has not loaded is not compared. The
/// plugin brings it in through its own run path, which
/// phosphor_install_seam_plugin() points at the app's library directory or
/// the libdir. A loaded library built before the note existed has no note, so
/// it is not compared either.
[[nodiscard]] PHOSPHORREGISTRY_EXPORT QString abiMismatch(const QList<RepositoryVersion>& stamp,
                                                          const QList<RepositoryVersion>& loaded);

} // namespace PhosphorRegistry
