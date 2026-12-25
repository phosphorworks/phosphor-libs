// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "pagewriter.h"
#include "prose.h"

#include <QLatin1String>
#include <QStringList>

namespace PhosphorIpcCli {

namespace {

// The escape for a character by its number.
QString glyph(uint point)
{
    return QStringLiteral("\\[u%1]").arg(QString::number(point, 16).toUpper(), 4, QLatin1Char('0'));
}

// Escapes text for roff. The result is ASCII, so the page does not depend on
// the encoding that a formatter expects.
QString escaped(const QString& text)
{
    QString out;
    out.reserve(text.size());
    const QList<uint> points = text.toUcs4();
    for (const uint point : points) {
        switch (point) {
        case '\\':
            out += QLatin1String("\\[rs]");
            break;
        // Without the escape, a formatter makes typographic characters of
        // these, which a user cannot paste into a shell.
        case '-':
            out += QLatin1String("\\-");
            break;
        case '\'':
            out += QLatin1String("\\[aq]");
            break;
        case '`':
            out += QLatin1String("\\[ga]");
            break;
        case '^':
            out += QLatin1String("\\[ha]");
            break;
        case '~':
            out += QLatin1String("\\[ti]");
            break;
        // It ends the argument of a macro.
        case '"':
            out += QLatin1String("\\[dq]");
            break;
        // The space that does not break, and the hyphen that does not show.
        case 0xA0:
            out += QLatin1String("\\~");
            break;
        case 0xAD:
            out += QLatin1String("\\%");
            break;
        default:
            if (point < 0x80) {
                out += QChar(point);
            } else {
                out += glyph(point);
            }
        }
    }
    return out;
}

// Text for a comment, which no formatter shows. Only the characters outside
// of ASCII get an escape.
QString asciiText(const QString& text)
{
    QString out;
    const QList<uint> points = text.toUcs4();
    for (const uint point : points) {
        out += point < 0x80 ? QString(QChar(point)) : glyph(point);
    }
    return out;
}

QString inlineText(const QString& prose)
{
    QString out;
    const QList<ProsePart> parts = splitProse(prose.trimmed());
    for (const ProsePart& part : parts) {
        out += part.isCode ? QStringLiteral("\\fB%1\\fR").arg(escaped(part.text)) : escaped(part.text);
    }
    return out;
}

// The title of a section, in capitals as in each man page. Code keeps its
// letters. The title is bold already.
QString titleText(const QString& prose)
{
    QString out;
    const QList<ProsePart> parts = splitProse(prose.trimmed());
    for (const ProsePart& part : parts) {
        out += escaped(part.isCode ? part.text : part.text.toUpper());
    }
    return out;
}

class ManWriter : public PageWriter
{
public:
    explicit ManWriter(const PageHead& head)
    {
        // In two parts, because REUSE reads a whole tag as the license of this file.
        m_lines.append(
            QStringLiteral(".\\\" SPDX-%1 %2").arg(QLatin1String("FileCopyrightText:"), asciiText(head.copyright)));
        m_lines.append(
            QStringLiteral(".\\\" SPDX-%1 %2").arg(QLatin1String("License-Identifier:"), asciiText(head.license)));
        m_lines.append(QStringLiteral(".\\\" phosphor-ipc-reference makes this page. Do not edit it."));
        // No date: the page is the same in each build.
        m_lines.append(
            QStringLiteral(".TH \"%1\" 1 \"\" \"%2\"").arg(escaped(head.name.toUpper()), escaped(head.project)));
        // No word is cut at the end of a line, because many are names, and
        // the lines are not justified. From groff 1.24, each macro sets both
        // again from HY and AD, so the requests alone do nothing there. An
        // older groff reads HY and AD at .TH at the latest, so it needs the requests.
        m_lines.append(QStringLiteral(".nr HY 0"));
        m_lines.append(QStringLiteral(".ds AD l"));
        m_lines.append(QStringLiteral(".nh"));
        m_lines.append(QStringLiteral(".ad l"));
        section(QStringLiteral("Name"));
        addText(escaped(head.name) + QLatin1String(" \\- ") + inlineText(head.summary));
    }

    void section(const QString& title) override
    {
        endEntry();
        m_lines.append(QStringLiteral(".SH \"%1\"").arg(titleText(title)));
    }

    void part(const QString& title) override
    {
        endEntry();
        m_lines.append(QStringLiteral(".SS \"%1\"").arg(escaped(title)));
    }

    void entry(const QString& title, const QString& command) override
    {
        Q_UNUSED(title)
        endEntry();
        m_lines.append(QStringLiteral(".PP"));
        addText(QStringLiteral("\\fB%1\\fR").arg(escaped(command)));
        m_lines.append(QStringLiteral(".RS 4"));
        m_isInEntry = true;
    }

    void paragraph(const QString& prose) override
    {
        m_lines.append(QStringLiteral(".PP"));
        addText(inlineText(prose));
    }

    void code(const QString& lines) override
    {
        m_lines.append(QStringLiteral(".PP"));
        m_lines.append(QStringLiteral(".RS 4"));
        m_lines.append(QStringLiteral(".nf"));
        const QStringList all = lines.split(QLatin1Char('\n'));
        for (const QString& line : all) {
            addText(escaped(line));
        }
        m_lines.append(QStringLiteral(".fi"));
        m_lines.append(QStringLiteral(".RE"));
    }

    void list(const ListHeads& heads, const QList<ListItem>& items) override
    {
        if (!heads.label.isEmpty()) {
            m_lines.append(QStringLiteral(".PP"));
            addText(escaped(heads.label) + QLatin1Char(':'));
        }
        for (const ListItem& item : items) {
            m_lines.append(QStringLiteral(".TP"));
            const QString facts = item.facts.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(escaped(item.facts));
            addText(QStringLiteral("\\fB%1\\fR").arg(escaped(item.term)) + facts);
            addText(inlineText(item.text));
        }
    }

    void link(const QString& title, const QString& address) override
    {
        Q_UNUSED(title)
        Q_UNUSED(address)
    }

    QString finish() override
    {
        endEntry();
        return m_lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    }

private:
    void endEntry()
    {
        if (m_isInEntry) {
            m_lines.append(QStringLiteral(".RE"));
            m_isInEntry = false;
        }
    }

    // A line of text. `\&` keeps a point or a space at its start from being a
    // request or a break, and an empty line from being one too.
    void addText(const QString& text)
    {
        const bool isPlain = !text.isEmpty() && text.at(0) != QLatin1Char('.') && text.at(0) != QLatin1Char(' ');
        m_lines.append(isPlain ? text : QLatin1String("\\&") + text);
    }

    QStringList m_lines;
    bool m_isInEntry = false;
};

} // namespace

std::unique_ptr<PageWriter> manWriter(const PageHead& head)
{
    return std::make_unique<ManWriter>(head);
}

} // namespace PhosphorIpcCli
