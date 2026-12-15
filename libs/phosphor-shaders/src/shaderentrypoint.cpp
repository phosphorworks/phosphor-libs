// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShaders/ShaderEntryPoint.h>

#include <PhosphorShaders/ShaderParamPreamble.h>

#include <QStringView>

namespace PhosphorShaders {

QString stripGlslComments(const QString& source)
{
    const QStringView view(source);
    const qsizetype firstSlash = view.indexOf(QLatin1Char('/'));
    if (firstSlash < 0) {
        return source;
    }

    QString out;
    out.reserve(source.size());
    const qsizetype n = view.size();
    qsizetype chunkStart = 0;
    qsizetype i = firstSlash;
    while (i >= 0 && i < n) {
        if (i + 1 < n) {
            const QChar next = view.at(i + 1);
            // Line comment: drop everything up to (but not including) the newline,
            // which the next chunk copies so line numbering is preserved.
            if (next == QLatin1Char('/')) {
                if (i > chunkStart) {
                    out.append(view.sliced(chunkStart, i - chunkStart));
                }
                const qsizetype nl = view.indexOf(QLatin1Char('\n'), i + 2);
                if (nl < 0) {
                    chunkStart = n;
                    break;
                }
                chunkStart = nl;
                i = view.indexOf(QLatin1Char('/'), nl + 1);
                continue;
            }
            // Block comment: drop the body but re-emit each contained newline so
            // the stripped source keeps the same line count as the original.
            if (next == QLatin1Char('*')) {
                if (i > chunkStart) {
                    out.append(view.sliced(chunkStart, i - chunkStart));
                }
                const qsizetype bodyStart = i + 2;
                const qsizetype closeIdx = view.indexOf(u"*/", bodyStart);
                const qsizetype bodyEnd = closeIdx < 0 ? n : closeIdx;
                const qsizetype nlCount = view.sliced(bodyStart, bodyEnd - bodyStart).count(QLatin1Char('\n'));
                for (qsizetype k = 0; k < nlCount; ++k) {
                    out.append(QLatin1Char('\n'));
                }
                if (closeIdx < 0) {
                    chunkStart = n;
                    break;
                }
                chunkStart = closeIdx + 2;
                i = view.indexOf(QLatin1Char('/'), chunkStart);
                continue;
            }
        }
        i = view.indexOf(QLatin1Char('/'), i + 1);
    }
    if (chunkStart < n) {
        out.append(view.sliced(chunkStart, n - chunkStart));
    }
    return out;
}

namespace {

constexpr bool isGlslWordChar(char16_t u) noexcept
{
    return (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z') || (u >= u'0' && u <= u'9') || u == u'_';
}

bool hasWordBoundaries(QStringView view, qsizetype start, qsizetype len) noexcept
{
    if (start > 0 && isGlslWordChar(view.at(start - 1).unicode())) {
        return false;
    }
    const qsizetype end = start + len;
    if (end < view.size() && isGlslWordChar(view.at(end).unicode())) {
        return false;
    }
    return true;
}

/// Match `\bvoid\s+main\s*\(\s*(?:void\s*)?\)\s*\{` on comment-stripped GLSL.
bool definesMainInStripped(QStringView stripped) noexcept
{
    constexpr QStringView kVoid = u"void";
    constexpr QStringView kMain = u"main";
    const qsizetype n = stripped.size();
    qsizetype pos = 0;
    while (pos < n) {
        const qsizetype hit = stripped.indexOf(kVoid, pos);
        if (hit < 0) {
            return false;
        }
        pos = hit + kVoid.size();
        if (!hasWordBoundaries(stripped, hit, kVoid.size())) {
            continue;
        }
        qsizetype p = pos;
        const qsizetype wsStart = p;
        while (p < n && stripped.at(p).isSpace()) {
            ++p;
        }
        if (p == wsStart || !stripped.sliced(p).startsWith(kMain) || !hasWordBoundaries(stripped, p, kMain.size())) {
            continue;
        }
        p += kMain.size();
        while (p < n && stripped.at(p).isSpace()) {
            ++p;
        }
        if (p >= n || stripped.at(p) != u'(') {
            continue;
        }
        ++p;
        while (p < n && stripped.at(p).isSpace()) {
            ++p;
        }
        if (stripped.sliced(p).startsWith(kVoid) && hasWordBoundaries(stripped, p, kVoid.size())) {
            p += kVoid.size();
            while (p < n && stripped.at(p).isSpace()) {
                ++p;
            }
        }
        if (p >= n || stripped.at(p) != u')') {
            continue;
        }
        ++p;
        while (p < n && stripped.at(p).isSpace()) {
            ++p;
        }
        if (p < n && stripped.at(p) == u'{') {
            return true;
        }
    }
    return false;
}

/// Match `\b<name>\s*\([^)]*\)\s*\{` on comment-stripped GLSL.
bool definesFunctionInStripped(QStringView stripped, QStringView name) noexcept
{
    if (name.isEmpty()) {
        return false;
    }
    const qsizetype n = stripped.size();
    qsizetype pos = 0;
    while (pos < n) {
        const qsizetype hit = stripped.indexOf(name, pos);
        if (hit < 0) {
            return false;
        }
        pos = hit + name.size();
        if (!hasWordBoundaries(stripped, hit, name.size())) {
            continue;
        }
        qsizetype p = pos;
        while (p < n && stripped.at(p).isSpace()) {
            ++p;
        }
        if (p >= n || stripped.at(p) != u'(') {
            continue;
        }
        const qsizetype closeParen = stripped.indexOf(QLatin1Char(')'), p + 1);
        if (closeParen < 0) {
            return false;
        }
        p = closeParen + 1;
        while (p < n && stripped.at(p).isSpace()) {
            ++p;
        }
        if (p < n && stripped.at(p) == u'{') {
            return true;
        }
    }
    return false;
}

} // namespace

bool definesMain(const QString& expandedSource)
{
    const QString stripped = stripGlslComments(expandedSource);
    return definesMainInStripped(QStringView(stripped));
}

bool definesFunction(const QString& expandedSource, const QString& functionName)
{
    if (functionName.isEmpty()) {
        return false;
    }
    const QString stripped = stripGlslComments(expandedSource);
    return definesFunctionInStripped(QStringView(stripped), QStringView(functionName));
}

QString composeEntryPoint(const QString& expandedSource, const QList<EntryCandidate>& candidates)
{
    // Strip comments once and check main() plus every candidate against the
    // same comment-free source.
    const QString stripped = stripGlslComments(expandedSource);
    const QStringView strippedView(stripped);
    if (definesMainInStripped(strippedView)) {
        return expandedSource;
    }
    for (const EntryCandidate& cand : candidates) {
        if (!definesFunctionInStripped(strippedView, QStringView(cand.functionName))) {
            continue;
        }
        // A direction-dispatched pair (pIn requires pOut) only matches when
        // every required companion is also defined.
        bool allPresent = true;
        for (const QString& req : cand.alsoRequires) {
            if (!definesFunctionInStripped(strippedView, QStringView(req))) {
                allPresent = false;
                break;
            }
        }
        if (!allPresent) {
            continue;
        }
        QString out;
        out.reserve(expandedSource.size() + cand.generatedMain.size() + 2);
        out.append(expandedSource);
        if (!out.endsWith(QLatin1Char('\n'))) {
            out.append(QLatin1Char('\n'));
        }
        out.append(cand.generatedMain);
        if (!out.endsWith(QLatin1Char('\n'))) {
            out.append(QLatin1Char('\n'));
        }
        return out;
    }
    return expandedSource;
}

QString assembleEntryPoint(const QString& raw, const QString& prologue, const QList<EntryCandidate>& candidates)
{
    if (candidates.isEmpty() || definesMain(raw)) {
        return raw;
    }
    QString combined;
    const bool hasVersion = versionDirectiveEnd(prologue) >= 0;
    const QString anchor = hasVersion ? lineDirective(1, 0) : QString();
    combined.reserve(prologue.size() + anchor.size() + raw.size() + 1);
    combined.append(prologue);
    if (hasVersion) {
        if (!combined.endsWith(QLatin1Char('\n'))) {
            combined.append(QLatin1Char('\n'));
        }
        combined.append(anchor);
    }
    combined.append(raw);
    return composeEntryPoint(combined, candidates);
}

} // namespace PhosphorShaders
