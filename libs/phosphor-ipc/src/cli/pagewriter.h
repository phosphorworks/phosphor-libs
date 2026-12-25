// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QList>
#include <QString>

#include <memory>

namespace PhosphorIpcCli {

// The heads of a table of a Markdown page. A man page uses `label` alone, as
// the line above the list. An empty head leaves its part out.
struct ListHeads
{
    QString label = {};
    QString term = {};
    QString facts = {};
    QString text = {};
};

struct ListItem
{
    // Code, such as the name of an argument.
    QString term = {};
    // Plain text, such as "integer in px; from 1 to 9".
    QString facts = {};
    // Prose.
    QString text = {};
};

// Writes one page. Every text comes in without markup, and the writer escapes
// it. Prose can have code between two backticks.
class PageWriter
{
public:
    virtual ~PageWriter() = default;

    virtual void section(const QString& title) = 0;
    // A part of a section, such as a target.
    virtual void part(const QString& title) = 0;
    // A function or an event of the part, with the command line that uses it.
    virtual void entry(const QString& title, const QString& command) = 0;
    virtual void paragraph(const QString& prose) = 0;
    // Lines that keep their form.
    virtual void code(const QString& lines) = 0;
    virtual void list(const ListHeads& heads, const QList<ListItem>& items) = 0;
    // A link of the page to another page. A man page has none.
    virtual void link(const QString& title, const QString& address) = 0;

    // The page, with one newline at its end.
    [[nodiscard]] virtual QString finish() = 0;
};

struct PageHead
{
    // The name of the program.
    QString name;
    // The title of the Markdown page, and the paragraph under it.
    QString title;
    QString introduction;
    // What the program does, for the first line of the man page.
    QString summary;
    // The name of the project, at the foot of the man page.
    QString project;
    QString copyright;
    QString license;
};

[[nodiscard]] std::unique_ptr<PageWriter> markdownWriter(const PageHead& head);
[[nodiscard]] std::unique_ptr<PageWriter> manWriter(const PageHead& head);

} // namespace PhosphorIpcCli
