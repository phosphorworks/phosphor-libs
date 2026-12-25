// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "pagewriter.h"
#include "prose.h"

#include <QLatin1String>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace PhosphorIpcCli {

namespace {

// The length of the longest run of backticks.
qsizetype longestFence(const QString& text)
{
    qsizetype longest = 0;
    qsizetype run = 0;
    for (const QChar c : text) {
        run = c == QLatin1Char('`') ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    return longest;
}

QString codeSpan(const QString& code)
{
    const QString fence(longestFence(code) + 1, QLatin1Char('`'));
    // Markdown takes one space from each end, when both ends have one.
    const bool isPadded = code.startsWith(QLatin1Char('`')) || code.endsWith(QLatin1Char('`'))
        || (code.startsWith(QLatin1Char(' ')) && code.endsWith(QLatin1Char(' ')));
    const QString pad = isPadded ? QStringLiteral(" ") : QString();
    return fence + pad + code + pad + fence;
}

enum class Place {
    Line,
    LinkText,
    // A pipe ends a cell, also inside code and inside an address.
    Cell,
};

QString pipesFor(Place place, QString text)
{
    return place == Place::Cell ? text.replace(QLatin1Char('|'), QLatin1String("\\|")) : text;
}

// Escapes each character that Markdown can take as markup inside a line.
QString escapedWord(QStringView text)
{
    static const QString special = QStringLiteral("\\`*[]<>|~#$");
    static const QRegularExpression entity(QStringLiteral("\\A&(?:#[0-9]+|#[xX][0-9a-fA-F]+|[A-Za-z][A-Za-z0-9]*);"));
    QString out;
    out.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        bool isMarkup = special.contains(c);
        if (c == QLatin1Char('_')) {
            // Inside a word it is no markup.
            isMarkup = i == 0 || i + 1 == text.size() || !text.at(i - 1).isLetterOrNumber()
                || !text.at(i + 1).isLetterOrNumber();
        } else if (c == QLatin1Char('&')) {
            isMarkup = entity.matchView(text.sliced(i)).hasMatch();
        }
        if (isMarkup) {
            out += QLatin1Char('\\');
        }
        out += c;
    }
    return out;
}

// GitHub makes a link of an address in the text, and would take a backslash as
// a part of it. An address thus becomes a link here, without the escapes. Its
// end is that of GitHub: a sign at the end of a sentence is no part of it, and
// a parenthesis is one only as a pair.
QString escaped(const QString& text, Place place)
{
    // Markdown has no link inside the text of a link.
    if (place == Place::LinkText) {
        return escapedWord(text);
    }
    static const QRegularExpression address(
        QStringLiteral("\\b(?:(?:https?|ftp)://|(?<www>www\\.))"
                       "(?:[^\\s<>`\"\\[\\]()]|\\([^\\s<>`\"\\[\\]()]*\\))+(?<![.,;:!?'])"),
        QRegularExpression::CaseInsensitiveOption);
    QString out;
    qsizetype at = 0;
    auto matches = address.globalMatch(text);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const QString found = match.captured();
        out += escapedWord(QStringView(text).sliced(at, match.capturedStart() - at));
        if (match.hasCaptured(QStringLiteral("www"))) {
            // An exclamation mark before the bracket would make an image.
            if (out.endsWith(QLatin1Char('!'))) {
                out.insert(out.size() - 1, QLatin1Char('\\'));
            }
            // The address of a link needs a scheme.
            out += QStringLiteral("[%1](<http://%2>)").arg(escapedWord(found), pipesFor(place, found));
        } else {
            out += QLatin1Char('<') + pipesFor(place, found) + QLatin1Char('>');
        }
        at = match.capturedEnd();
    }
    return out + escapedWord(QStringView(text).sliced(at));
}

QString codeFor(Place place, const QString& code)
{
    return pipesFor(place, codeSpan(code));
}

QString inlineText(const QString& prose, Place place = Place::Line)
{
    QString out;
    const QList<ProsePart> parts = splitProse(prose.trimmed());
    for (const ProsePart& part : parts) {
        out += part.isCode ? codeFor(place, part.text) : escaped(part.text, place);
    }
    return out;
}

// The text as a paragraph: its first characters start no list and no rule.
QString paragraphText(const QString& prose)
{
    static const QRegularExpression block(QStringLiteral("\\A(?:[-+=]|[0-9]{1,9}(?=[.)]))"));
    QString out = inlineText(prose);
    const QRegularExpressionMatch match = block.match(out);
    if (match.hasMatch()) {
        const bool isNumber = out.at(0).isDigit();
        out.insert(isNumber ? match.capturedLength() : 0, QLatin1Char('\\'));
    }
    return out;
}

class MarkdownWriter : public PageWriter
{
public:
    explicit MarkdownWriter(const PageHead& head)
    {
        // In two parts, because REUSE reads a whole tag as the license of this file.
        m_blocks.append(QStringLiteral("<!-- SPDX-%1 %2 -->\n<!-- SPDX-%3 %4 -->")
                            .arg(QLatin1String("FileCopyrightText:"), head.copyright,
                                 QLatin1String("License-Identifier:"), head.license));
        m_blocks.append(QLatin1String("# ") + inlineText(head.title));
        paragraph(head.introduction);
        m_blocks.append(QStringLiteral("<!-- phosphor-ipc-reference makes this page. Do not edit it. -->"));
    }

    void section(const QString& title) override
    {
        m_blocks.append(QLatin1String("## ") + inlineText(title));
    }

    void part(const QString& title) override
    {
        m_blocks.append(QLatin1String("### ") + inlineText(title));
    }

    void entry(const QString& title, const QString& command) override
    {
        m_blocks.append(QLatin1String("#### ") + escapedWord(title));
        code(command);
    }

    void paragraph(const QString& prose) override
    {
        m_blocks.append(paragraphText(prose));
    }

    void code(const QString& lines) override
    {
        const QString fence(std::max<qsizetype>(3, longestFence(lines) + 1), QLatin1Char('`'));
        m_blocks.append(fence + QLatin1String("text\n") + lines + QLatin1Char('\n') + fence);
    }

    void list(const ListHeads& heads, const QList<ListItem>& items) override
    {
        QStringList rows{QLatin1String("| ") + heads.term, QStringLiteral("| ---")};
        const auto addHead = [&rows](const QString& head) {
            if (!head.isEmpty()) {
                rows[0] += QLatin1String(" | ") + head;
                rows[1] += QLatin1String(" | ---");
            }
        };
        addHead(heads.facts);
        addHead(heads.text);
        for (const ListItem& item : items) {
            QString row = QLatin1String("| ") + codeFor(Place::Cell, item.term);
            if (!heads.facts.isEmpty()) {
                row += QLatin1String(" | ") + escaped(item.facts, Place::Cell);
            }
            if (!heads.text.isEmpty()) {
                row += QLatin1String(" | ") + inlineText(item.text, Place::Cell);
            }
            rows.append(row);
        }
        m_blocks.append(rows.join(QLatin1String(" |\n")) + QLatin1String(" |"));
    }

    void link(const QString& title, const QString& address) override
    {
        QString target = address;
        target.replace(QLatin1Char('\\'), QLatin1String("\\\\"))
            .replace(QLatin1Char('<'), QLatin1String("\\<"))
            .replace(QLatin1Char('>'), QLatin1String("\\>"));
        const QString line = QStringLiteral("- [%1](<%2>)").arg(inlineText(title, Place::LinkText), target);
        // The items of one list have no empty line between them.
        if (m_blocks.constLast().startsWith(QLatin1String("- ["))) {
            m_blocks.last() += QLatin1Char('\n') + line;
        } else {
            m_blocks.append(line);
        }
    }

    QString finish() override
    {
        return m_blocks.join(QLatin1String("\n\n")) + QLatin1Char('\n');
    }

private:
    QStringList m_blocks;
};

} // namespace

std::unique_ptr<PageWriter> markdownWriter(const PageHead& head)
{
    return std::make_unique<MarkdownWriter>(head);
}

} // namespace PhosphorIpcCli
