// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShaders/ShaderIncludeResolver.h>

#include <PhosphorShaders/ShaderParamPreamble.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStringView>

#include <algorithm>
#include <cstdint>
#include <limits>

namespace PhosphorShaders {

namespace {

bool parseDecimalInt(QStringView view, qsizetype& pos, int& outValue)
{
    const qsizetype start = pos;
    int value = 0;
    while (pos < view.size()) {
        const char16_t ch = view.at(pos).unicode();
        if (ch < u'0' || ch > u'9') {
            break;
        }
        const int digit = static_cast<int>(ch - u'0');
        if (value > (std::numeric_limits<int>::max() - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
        ++pos;
    }
    if (pos == start) {
        return false;
    }
    outValue = value;
    return true;
}

/// Match `^#line PHOSPHOR_LINE_(\d+)_(\d+) (\d+)\s*$` without regex allocation.
bool parseLineDirectiveAnchor(QStringView line, int& outSrc1, int& outLineNo, int& outSrc2)
{
    constexpr QStringView kPrefix = u"#line PHOSPHOR_LINE_";
    if (!line.startsWith(kPrefix)) {
        return false;
    }
    qsizetype pos = kPrefix.size();
    if (!parseDecimalInt(line, pos, outSrc1)) {
        return false;
    }
    if (pos >= line.size() || line.at(pos) != u'_') {
        return false;
    }
    ++pos;
    if (!parseDecimalInt(line, pos, outLineNo)) {
        return false;
    }
    if (pos >= line.size() || line.at(pos) != u' ') {
        return false;
    }
    ++pos;
    if (!parseDecimalInt(line, pos, outSrc2)) {
        return false;
    }
    while (pos < line.size()) {
        if (!line.at(pos).isSpace()) {
            return false;
        }
        ++pos;
    }
    return true;
}

/// Match `^\s*#include\s+([\"<])([^\">]+)[\">]\s*$` without regex allocation.
bool parseIncludeDirective(QStringView line, QChar& outQuote, QStringView& outPath)
{
    qsizetype pos = 0;
    const qsizetype len = line.size();
    while (pos < len && line.at(pos).isSpace()) {
        ++pos;
    }
    constexpr QStringView kInclude = u"#include";
    if (!line.sliced(pos).startsWith(kInclude)) {
        return false;
    }
    pos += kInclude.size();
    const qsizetype wsStart = pos;
    while (pos < len && line.at(pos).isSpace()) {
        ++pos;
    }
    if (pos == wsStart || pos >= len) {
        return false;
    }
    const QChar quote = line.at(pos);
    if (quote != u'"' && quote != u'<') {
        return false;
    }
    ++pos;
    const qsizetype pathStart = pos;
    while (pos < len && line.at(pos) != u'"' && line.at(pos) != u'>') {
        ++pos;
    }
    if (pos == pathStart || pos >= len) {
        return false;
    }
    const QStringView path = line.sliced(pathStart, pos - pathStart);
    ++pos; // consume closing '"' or '>'
    while (pos < len) {
        if (!line.at(pos).isSpace()) {
            return false;
        }
        ++pos;
    }
    outQuote = quote;
    outPath = path;
    return true;
}

QString tryReadFile(const QString& path, QString* outError)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (outError) {
            *outError = QStringLiteral("Cannot open include: ") + path + QStringLiteral(" (") + file.errorString()
                + QLatin1Char(')');
        }
        return QString();
    }
    // Read one byte past the limit rather than trusting size(): the file can
    // grow between the stat and the read.
    const QByteArray bytes = file.read(ShaderIncludeResolver::MaxIncludeBytes + 1);
    if (bytes.size() > ShaderIncludeResolver::MaxIncludeBytes) {
        if (outError) {
            *outError = QStringLiteral("Include too large: %1 (max %2 bytes)")
                            .arg(path)
                            .arg(ShaderIncludeResolver::MaxIncludeBytes);
        }
        return QString();
    }
    // Return a guaranteed non-null result on success (an empty file decodes to
    // a null QString), so the caller distinguishes a genuine open-failure
    // (null) from a valid empty include (empty, non-null) WITHOUT depending on
    // whether an error sink was supplied.
    QString content = QString::fromUtf8(bytes);
    if (content.startsWith(QChar(0xFEFF))) {
        content.remove(0, 1); // a UTF-8 byte-order mark is an encoding marker, not GLSL
    }
    return content.isNull() ? QStringLiteral("") : content;
}

QString expandIncludesRecursive(const QString& source, const QString& currentFileDir, const QStringList& includePaths,
                                int depth, QSet<QString>& seenCanonical, QString* outError,
                                QStringList* outIncludedPaths, int thisSourceIndex, int& nextSourceIndex,
                                QStringList* outSourcePaths)
{
    if (depth > ShaderIncludeResolver::MaxIncludeDepth) {
        if (outError) {
            *outError = QStringLiteral("Include depth exceeded (max %1)").arg(ShaderIncludeResolver::MaxIncludeDepth);
        }
        return QString();
    }

    QString result;
    result.reserve(source.size() + 256);
    const QStringView sourceView(source);

    // `li` is the 0-based line index in `source`. Source line number is
    // `li + 1 + lineOffset`. The offset stays zero until a `#line` re-anchor
    // appears, such as after a family prologue.
    int64_t lineOffset = 0;
    int li = 0;
    qsizetype pos = 0;
    while (true) {
        const qsizetype nl = sourceView.indexOf(QLatin1Char('\n'), pos);
        const QStringView line = nl < 0 ? sourceView.sliced(pos) : sourceView.sliced(pos, nl - pos);

        int src1 = 0;
        int anchoredLine = 0;
        int src2 = 0;
        if (parseLineDirectiveAnchor(line, src1, anchoredLine, src2) && src1 == src2 && src1 == thisSourceIndex) {
            // The next line, index li + 1, is the anchored line.
            lineOffset = static_cast<int64_t>(anchoredLine) - (static_cast<int64_t>(li) + 2);
        }

        QChar quote;
        QStringView rawIncludePath;
        if (!parseIncludeDirective(line, quote, rawIncludePath)) {
            result.append(line);
            result.append(QLatin1Char('\n'));
            if (nl < 0) {
                break;
            }
            pos = nl + 1;
            ++li;
            continue;
        }

        const QString includeName = rawIncludePath.trimmed().toString();
        if (includeName.isEmpty()) {
            if (outError) {
                *outError = QStringLiteral("Empty include path");
            }
            return QString();
        }

        // The generated `p_<id>` autocomplete sidecar is an editor-only aid.
        if (QFileInfo(includeName).fileName() == QLatin1String(ShaderIncludeResolver::GeneratedPreambleInclude)) {
            result.append(u"// [include skipped: generated preamble] ");
            result.append(line);
            result.append(QLatin1Char('\n'));
            if (nl < 0) {
                break;
            }
            pos = nl + 1;
            ++li;
            continue;
        }

        if (QDir::isAbsolutePath(includeName)) {
            if (outError) {
                *outError = QStringLiteral("Absolute include path not allowed: ") + includeName;
            }
            return QString();
        }

        QString resolvedPath;
        auto tryDir = [&](const QString& dir) -> bool {
            if (dir.isEmpty()) {
                return false;
            }
            const QString candidate = QDir(dir).absoluteFilePath(includeName);
            const QFileInfo info(candidate);
            if (info.exists() && info.isFile()) {
                resolvedPath = info.canonicalFilePath();
                return true;
            }
            return false;
        };
        if (quote != QLatin1Char('"') || !tryDir(currentFileDir)) {
            for (const QString& dir : includePaths) {
                if (tryDir(dir)) {
                    break;
                }
            }
        }

        if (resolvedPath.isEmpty()) {
            if (outError) {
                *outError = QStringLiteral("Include not found: ") + includeName;
            }
            return QString();
        }

        if (seenCanonical.contains(resolvedPath)) {
            result.append(u"// [include skipped: circular] ");
            result.append(line);
            result.append(QLatin1Char('\n'));
            if (nl < 0) {
                break;
            }
            pos = nl + 1;
            ++li;
            continue;
        }
        seenCanonical.insert(resolvedPath);

        const int childSourceIndex = ++nextSourceIndex;
        if (outIncludedPaths) {
            outIncludedPaths->append(resolvedPath);
        }
        if (outSourcePaths) {
            while (outSourcePaths->size() <= childSourceIndex) {
                outSourcePaths->append(QString());
            }
            (*outSourcePaths)[childSourceIndex] = resolvedPath;
        }

        const QString included = tryReadFile(resolvedPath, outError);
        if (included.isNull()) {
            return QString();
        }

        const QString newCurrentDir = QFileInfo(resolvedPath).absolutePath();
        const QString expanded =
            expandIncludesRecursive(included, newCurrentDir, includePaths, depth + 1, seenCanonical, outError,
                                    outIncludedPaths, childSourceIndex, nextSourceIndex, outSourcePaths);
        if (expanded.isNull()) {
            return QString();
        }
        seenCanonical.remove(resolvedPath);

        result.append(PhosphorShaders::lineDirective(1, childSourceIndex));
        result.append(expanded);
        if (!expanded.endsWith(QLatin1Char('\n'))) {
            result.append(QLatin1Char('\n'));
        }
        const int64_t rawResumed = static_cast<int64_t>(li) + 2 + lineOffset;
        const int resumedLine =
            static_cast<int>(std::clamp<int64_t>(rawResumed, 1, static_cast<int64_t>(std::numeric_limits<int>::max())));
        result.append(PhosphorShaders::lineDirective(resumedLine, thisSourceIndex));
        if (result.size() > ShaderIncludeResolver::MaxExpandedSize) {
            if (outError) {
                *outError = QStringLiteral("Expanded shader too large (max %1 characters)")
                                .arg(ShaderIncludeResolver::MaxExpandedSize);
            }
            return QString();
        }

        if (nl < 0) {
            break;
        }
        pos = nl + 1;
        ++li;
    }

    return result;
}

} // namespace

QString ShaderIncludeResolver::expandIncludes(const QString& source, const QString& currentFileDir,
                                              const QStringList& includePaths, QString* outError,
                                              QStringList* outIncludedPaths, QStringList* outSourcePaths)
{
    if (outError)
        outError->clear();
    if (outSourcePaths) {
        // Index 0 is the top-level source string. The resolver isn't told the
        // top-level file's path (only its directory), so it's seeded empty; the
        // caller fills it. Includes append at indices ≥ 1.
        outSourcePaths->clear();
        outSourcePaths->append(QString());
    }
    QSet<QString> seenCanonical;
    int nextSourceIndex = 0; // top-level source string is 0; first include becomes 1
    return expandIncludesRecursive(source, currentFileDir, includePaths, 0, seenCanonical, outError, outIncludedPaths,
                                   /*thisSourceIndex=*/0, nextSourceIndex, outSourcePaths);
}

} // namespace PhosphorShaders
