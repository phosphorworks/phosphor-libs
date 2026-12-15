// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/SearchRanker.h"

#include <QChar>
#include <QLatin1String>
#include <QStringView>
#include <QVarLengthArray>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace PhosphorControl {

void SearchRanker::prefold(SearchEntry& entry)
{
    entry.foldedTitle = foldForSearch(entry.title);
    entry.foldedSubtitle = foldForSearch(entry.subtitle);
    entry.foldedKeywords.clear();
    entry.foldedKeywords.reserve(entry.keywords.size());
    for (const QString& kw : entry.keywords) {
        entry.foldedKeywords.append(foldForSearch(kw));
    }
}

QString SearchRanker::foldForSearch(const QString& s)
{
    // Fast path for ASCII: NFD decomposition, non-spacing mark removal,
    // simple case-folding, and U+00DF mapping are all no-ops except A-Z -> a-z.
    const QChar* const data = s.constData();
    const qsizetype len = s.size();
    bool hasUpper = false;
    bool hasNonAscii = false;
    for (qsizetype i = 0; i < len; ++i) {
        const char16_t u = data[i].unicode();
        if (u >= 0x80) {
            hasNonAscii = true;
            break;
        }
        if (u >= u'A' && u <= u'Z') {
            hasUpper = true;
        }
    }
    if (!hasNonAscii) {
        if (!hasUpper) {
            return s;
        }
        QString out;
        out.resizeForOverwrite(len);
        QChar* const dst = out.data();
        for (qsizetype i = 0; i < len; ++i) {
            const char16_t u = data[i].unicode();
            dst[i] = (u >= u'A' && u <= u'Z') ? QChar(static_cast<char16_t>(u + 32)) : QChar(u);
        }
        return out;
    }

    // Decompose so an accent becomes a separate combining mark, drop those
    // marks, then case-fold. Map U+00DF after case-folding because Qt's
    // simple case fold lowers U+1E9E to U+00DF but never expands it to "ss".
    const QString decomposed = s.normalized(QString::NormalizationForm_D);
    QString stripped;
    bool anyMark = false;
    for (const QChar c : decomposed) {
        if (c.category() == QChar::Mark_NonSpacing) {
            anyMark = true;
            break;
        }
    }
    if (anyMark) {
        stripped.reserve(decomposed.size());
        for (const QChar c : decomposed) {
            if (c.category() != QChar::Mark_NonSpacing) {
                stripped.append(c);
            }
        }
    } else {
        stripped = decomposed;
    }
    QString folded = stripped.toCaseFolded();
    if (folded.contains(QChar(0x00DF))) {
        folded.replace(QChar(0x00DF), QLatin1String("ss"));
    }
    return folded;
}

namespace {

// True if `n` is a prefix of a word inside `hay` (a word starts at index 0
// or after any non-alphanumeric character). Pure scan, no QRegularExpression.
bool wordStartPrefix(QStringView hay, QStringView n)
{
    if (n.isEmpty() || n.size() > hay.size()) {
        return false;
    }
    const QChar first = n.at(0);
    const qsizetype lastStart = hay.size() - n.size();
    for (qsizetype i = 0; i <= lastStart; ++i) {
        if (hay.at(i) != first) {
            continue;
        }
        const bool isWordStart = (i == 0) || !hay.at(i - 1).isLetterOrNumber();
        if (isWordStart && hay.sliced(i, n.size()) == n) {
            return true;
        }
    }
    return false;
}

// Subsequence score: 0 if `n` is not an in-order subsequence of `hay`.
// Otherwise returns 120 to 330 based on gap count.
int subsequenceScore(QStringView hay, QStringView n)
{
    qsizetype hi = 0;
    int gaps = 0;
    qsizetype prevMatch = -1;
    const qsizetype nLen = n.size();
    const qsizetype hLen = hay.size();
    for (qsizetype ni = 0; ni < nLen; ++ni) {
        const qsizetype remaining = nLen - ni;
        const QChar target = n.at(ni);
        while (hi < hLen && hay.at(hi) != target) {
            ++hi;
        }
        if (hLen - hi < remaining) {
            return 0;
        }
        if (hi != prevMatch + 1) {
            ++gaps;
        }
        prevMatch = hi;
        ++hi;
    }
    return 360 - std::min(gaps, 8) * 30;
}

// Best tier score for a single already-folded field against an already-folded
// needle.
int fieldScore(QStringView f, QStringView needle)
{
    if (f.isEmpty() || needle.isEmpty() || f.size() < needle.size()) {
        return 0;
    }
    if (f.size() == needle.size()) {
        return (f == needle) ? 1000 : 0;
    }
    if (f.startsWith(needle)) {
        return 800;
    }
    if (wordStartPrefix(f, needle)) {
        return 600;
    }
    if (f.contains(needle)) {
        return 400;
    }
    if (needle.size() < 4) {
        return 0;
    }
    return subsequenceScore(f, needle);
}

int scoreWithFoldedNeedle(QStringView needle, const SearchEntry& entry)
{
    if (needle.isEmpty()) {
        return 0;
    }

    int best = 0;
    if (!entry.foldedTitle.isEmpty()) {
        best = fieldScore(entry.foldedTitle, needle);
    } else if (!entry.title.isEmpty()) {
        best = fieldScore(SearchRanker::foldForSearch(entry.title), needle);
    }
    if (best == 1000) {
        return best;
    }

    // Keywords cap at 850 (1000 * 85 / 100). Skip them when title already matches at or above 850.
    if (best < 850) {
        const bool haveFoldedKeywords = entry.foldedKeywords.size() == entry.keywords.size();
        for (qsizetype i = 0; i < entry.keywords.size(); ++i) {
            const int kwScore = haveFoldedKeywords
                ? fieldScore(entry.foldedKeywords.at(i), needle)
                : fieldScore(SearchRanker::foldForSearch(entry.keywords.at(i)), needle);
            best = std::max(best, kwScore * 85 / 100);
            if (best >= 850) {
                break;
            }
        }
    }

    // Subtitle caps at 600 (1000 * 60 / 100). Skip it when best is already 600 or higher.
    if (best < 600) {
        if (!entry.foldedSubtitle.isEmpty()) {
            best = std::max(best, fieldScore(entry.foldedSubtitle, needle) * 60 / 100);
        } else if (!entry.subtitle.isEmpty()) {
            best = std::max(best, fieldScore(SearchRanker::foldForSearch(entry.subtitle), needle) * 60 / 100);
        }
    }
    return best;
}

// Single-row Wagner-Fischer edit distance over already-folded views.
// Keeps the DP row on the stack for inputs whose shorter length is at most
// 127 UTF-16 code units, and spills to the heap past 127. When maxDistance
// is non-negative, stops early once the row minimum exceeds maxDistance and
// returns maxDistance + 1.
int editDistanceView(QStringView a, QStringView b, int maxDistance)
{
    if (a.size() < b.size()) {
        std::swap(a, b);
    }
    const qsizetype n = a.size();
    const qsizetype m = b.size();
    if (m == 0) {
        return static_cast<int>(n);
    }
    if (maxDistance >= 0 && (n - m) > maxDistance) {
        return maxDistance + 1;
    }

    QVarLengthArray<int, 128> row(m + 1);
    for (qsizetype j = 0; j <= m; ++j) {
        row[j] = static_cast<int>(j);
    }
    for (qsizetype i = 1; i <= n; ++i) {
        int prevDiag = row[0];
        row[0] = static_cast<int>(i);
        int rowMin = row[0];
        const QChar sc = a.at(i - 1);
        for (qsizetype j = 1; j <= m; ++j) {
            const int prevAbove = row[j];
            const int cost = (sc == b.at(j - 1)) ? 0 : 1;
            const int val = std::min({prevAbove + 1, row[j - 1] + 1, prevDiag + cost});
            row[j] = val;
            if (val < rowMin) {
                rowMin = val;
            }
            prevDiag = prevAbove;
        }
        if (maxDistance >= 0 && rowMin > maxDistance) {
            return maxDistance + 1;
        }
    }
    return row[m];
}

} // namespace

int SearchRanker::score(const QString& query, const SearchEntry& entry)
{
    return scoreWithFoldedNeedle(SearchRanker::foldForSearch(query.trimmed()), entry);
}

QVector<SearchEntry> SearchRanker::rank(const QString& query, const QVector<SearchEntry>& entries, int limit)
{
    const QString needle = SearchRanker::foldForSearch(query.trimmed());
    if (needle.isEmpty() || entries.isEmpty() || limit == 0) {
        return {};
    }

    // Score once and keep the original index so ties preserve input order.
    // Keeps up to 64 matching indices on the stack and spills to the heap past 64.
    struct Scored
    {
        int score;
        qsizetype index;
    };
    QVarLengthArray<Scored, 64> scored;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const int s = scoreWithFoldedNeedle(needle, entries.at(i));
        if (s > 0) {
            scored.push_back({s, i});
        }
    }

    const qsizetype count = (limit < 0) ? scored.size() : std::min<qsizetype>(limit, scored.size());
    const auto better = [](const Scored& a, const Scored& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.index < b.index;
    };
    if (count < scored.size()) {
        std::partial_sort(scored.begin(), scored.begin() + count, scored.end(), better);
    } else {
        std::sort(scored.begin(), scored.end(), better);
    }

    QVector<SearchEntry> out;
    out.reserve(count);
    for (qsizetype i = 0; i < count; ++i) {
        out.push_back(entries.at(scored.at(i).index));
    }
    return out;
}

int SearchRanker::editDistance(const QString& a, const QString& b)
{
    return editDistanceFolded(SearchRanker::foldForSearch(a), SearchRanker::foldForSearch(b));
}

int SearchRanker::editDistanceFolded(const QString& s, const QString& t)
{
    return editDistanceView(s, t, -1);
}

QString SearchRanker::closestTitle(const QString& query, const QVector<SearchEntry>& entries, int maxDistance)
{
    const QString needle = foldForSearch(query.trimmed());
    if (needle.isEmpty()) {
        return QString();
    }

    const int tolerance = (maxDistance >= 0) ? maxDistance : std::clamp(static_cast<int>(needle.size()) / 4, 1, 3);

    QString bestTitle;
    int bestDistance = tolerance + 1;
    for (const SearchEntry& entry : entries) {
        if (entry.title.isEmpty()) {
            continue;
        }
        QString fallback;
        const QStringView candidate = !entry.foldedTitle.isEmpty() ? QStringView(entry.foldedTitle)
                                                                   : QStringView(fallback = foldForSearch(entry.title));
        if (std::abs(needle.size() - candidate.size()) >= bestDistance) {
            continue;
        }
        const int d = editDistanceView(needle, candidate, bestDistance - 1);
        if (d < bestDistance) {
            bestDistance = d;
            bestTitle = entry.title;
            if (bestDistance == 0) {
                break;
            }
        }
    }
    return (bestDistance <= tolerance) ? bestTitle : QString();
}

} // namespace PhosphorControl
