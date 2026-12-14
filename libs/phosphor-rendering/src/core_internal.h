// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

/**
 * @file core_internal.h
 * @brief Shared constants and helper declarations for PhosphorRenderingCore TUs
 *
 * Quick-free internal header shared by shadercompiler.cpp and shaderpass_*.cpp.
 */

#include <PhosphorRendering/ShaderPass.h>

#include <QByteArray>
#include <QLoggingCategory>

namespace PhosphorRendering {

Q_DECLARE_LOGGING_CATEGORY(lcShaderPass)

/// Clear the filename+mtime cache that lives in shaderpass_core.cpp.
/// Called from ShaderCompiler::clearCache() so a single public clearCache()
/// call flushes both in-memory caches.
void clearFilenameShaderCache();

/// Fingerprint a list of canonical include paths (path + mtime per file,
/// sorted, deduplicated). Defined in shaderpass_core.cpp beside the cache key
/// it feeds. Call at expansion time, immediately after the load that produced
/// @p paths.
QByteArray includeFingerprint(QStringList paths);

/// Apply the T1.4 entry-point scaffold to a raw fragment source.
inline QString applyEntryAssembly(const QString& raw, const QString& prologue,
                                  const QList<PhosphorShaders::EntryCandidate>& candidates)
{
    return PhosphorShaders::assembleEntryPoint(raw, prologue, candidates);
}

/// Fingerprint the entry scaffold for the bake-cache key.
inline QByteArray entryScaffoldFingerprint(const QString& prologue,
                                           const QList<PhosphorShaders::EntryCandidate>& candidates)
{
    if (candidates.isEmpty() && prologue.isEmpty()) {
        return QByteArray();
    }
    QByteArray fp = prologue.toUtf8();
    for (const PhosphorShaders::EntryCandidate& c : candidates) {
        fp.append('\x1f');
        fp.append(c.functionName.toUtf8());
        fp.append('\x1f');
        fp.append(c.generatedMain.toUtf8());
        for (const QString& req : c.alsoRequires) {
            fp.append('\x1e');
            fp.append(req.toUtf8());
        }
    }
    return fp;
}

namespace RhiConstants {

inline constexpr float QuadVertices[] = {
    -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
};

static constexpr int ComponentX = 0;
static constexpr int ComponentY = 1;
static constexpr int ComponentZ = 2;
static constexpr int ComponentW = 3;

} // namespace RhiConstants

} // namespace PhosphorRendering
