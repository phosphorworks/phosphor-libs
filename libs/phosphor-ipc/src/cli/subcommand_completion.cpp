// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "arguments.h"
#include "completion.h"

#include <QLatin1String>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <optional>
#include <utility>

namespace PhosphorIpcCli {

namespace {

// The scripts. @NAME@ is the name of the program, and @FUNCTION@ the same as a
// part of the name of a function. Each one only runs
//
//   <program> completion --candidates SHELL -- WORD...
//
// and gives its answer to the shell. Each line of the answer has a kind (word,
// part or files), a value and a description, with tabs between them.

// bash gives the line and the part of the word that it replaces, because it
// splits a word at "=" and ":".
constexpr const char* BashScript = R"SCRIPT(# bash completion for @NAME@, from '@NAME@ completion bash'.

_@FUNCTION@_complete()
{
    local program=$1 kind value
    [[ $program == "~/"* ]] && program=$HOME/${program:2}
    COMPREPLY=()
    while IFS=$'\t' read -r kind value _; do
        case $kind in
        files)
            # What readline does without a completion.
            compopt -o default
            return
            ;;
        part) compopt -o nospace ;;
        esac
        COMPREPLY+=("$value")
    done < <("$program" completion --candidates bash -- "${COMP_LINE:0:COMP_POINT}" "$2" 2>/dev/null)
}

complete -F _@FUNCTION@_complete @NAME@
)SCRIPT";

constexpr const char* ZshScript = R"SCRIPT(#compdef @NAME@
# zsh completion for @NAME@, from '@NAME@ completion zsh'.

_@NAME@()
{
    local program=${(Q)words[1]} kind value text
    local -a whole parts
    [[ $program == '~/'* ]] && program=$HOME/${program[3,-1]}
    while IFS=$'\t' read -r kind value text; do
        if [[ $kind == files ]]; then
            [[ -n $value ]] && compset -P 1 '*='
            _files
            return
        fi
        # _describe ends the value at the first colon.
        value=${${value//\\/\\\\}//:/\\:}
        if [[ $kind == part ]]; then
            parts+=("$value:$text")
        else
            whole+=("$value:$text")
        fi
    done < <("$program" completion --candidates zsh -- "${(@Q)words[2,CURRENT-1]}" "${(Q)PREFIX}" 2>/dev/null)
    local ret=1
    (( $#whole )) && _describe -t values 'value' whole && ret=0
    (( $#parts )) && _describe -t parts 'value' parts -S '' && ret=0
    return ret
}

# As a file in $fpath, or read with source.
if [[ $funcstack[1] == _@NAME@ ]]; then
    _@NAME@ "$@"
else
    compdef _@NAME@ @NAME@
fi
)SCRIPT";

// fish adds no space after a value that ends with "." or "=".
constexpr const char* FishScript =
    R"SCRIPT(# fish completion for @NAME@, from '@NAME@ completion fish'. It needs fish 4.

function __@FUNCTION@_complete
    set -l words (commandline -xpc)
    set -l program $words[1]
    set -e words[1]
    set -l tab \t
    for line in ($program completion --candidates fish -- $words "$(commandline -ct)" 2>/dev/null)
        set -l parts (string split -m 2 $tab -- $line)
        if test "$parts[1]" = files
            set -l start (string length -- "$parts[2]")
            set -l file (string sub -s (math $start + 1) -- (commandline -ct))
            for path in (__fish_complete_path "$file")
                echo -- $parts[2]$path
            end
            return
        end
        printf '%s\t%s\n' $parts[2] $parts[3]
    end
end

complete -c @NAME@ -f -a '(__@FUNCTION@_complete)'
)SCRIPT";

// A shell completes a program, and not a word of the line of a host, such as
// "example ctl".
bool isProgram(const QString& name)
{
    static const QRegularExpression oneWord(
        QRegularExpression::anchoredPattern(QStringLiteral("[A-Za-z0-9_][A-Za-z0-9_.+-]*")));
    return oneWord.match(name).hasMatch();
}

const char* scriptFor(const QString& shell)
{
    if (shell == QLatin1String("bash")) {
        return BashScript;
    }
    if (shell == QLatin1String("zsh")) {
        return ZshScript;
    }
    return shell == QLatin1String("fish") ? FishScript : nullptr;
}

// The value as bash and readline need it, inside of `openQuote` or without
// quotes. Nothing when a quote cannot hold it.
std::optional<QString> quotedForBash(const QString& value, QChar openQuote)
{
    if (!openQuote.isNull()) {
        const QString special = openQuote == QLatin1Char('"') ? QStringLiteral("\"\\$`!") : QStringLiteral("'");
        const bool isPlain = std::none_of(value.cbegin(), value.cend(), [&special](QChar c) {
            return special.contains(c);
        });
        return isPlain ? std::optional<QString>(value) : std::nullopt;
    }
    static const QString plain = QStringLiteral("_-./:=@%+,");
    QString quoted;
    for (const QChar c : value) {
        if (c.unicode() < 0x80 && !c.isLetterOrNumber() && !plain.contains(c)) {
            quoted += QLatin1Char('\\');
        }
        quoted += c;
    }
    return quoted;
}

// Changes the candidates to the part of each that replaces `replaced`, the last
// part of the word at the cursor.
QList<Candidate> forBash(const QList<Candidate>& candidates, const LineWords& line, const QString& current,
                         const QString& replaced)
{
    // readline leaves the open quote out.
    const QString end = readLineWords(line.openQuote.isNull() ? replaced : line.openQuote + replaced).words.value(0);
    if (!current.endsWith(end)) {
        return {};
    }
    QList<Candidate> found;
    for (Candidate candidate : candidates) {
        if (candidate.kind != Candidate::Kind::Files) {
            const std::optional<QString> value =
                quotedForBash(candidate.value.mid(current.size() - end.size()), line.openQuote);
            if (!value || value->isEmpty()) {
                continue;
            }
            candidate.value = *value;
        }
        found.append(candidate);
    }
    return found;
}

int printCandidates(const QString& command, const QList<Candidate>& candidates)
{
    QTextStream out(stdout);
    for (const Candidate& candidate : candidates) {
        switch (candidate.kind) {
        case Candidate::Kind::Word:
            out << "word";
            break;
        case Candidate::Kind::Part:
            out << "part";
            break;
        case Candidate::Kind::Files:
            out << "files";
            break;
        }
        out << "\t" << candidate.value << "\t" << candidate.description << "\n";
    }
    return isWritten(out) ? ExitSuccess : failOutput(command);
}

} // namespace

int runCompletion(const QStringList& args, const QString& socketPath, const Output& output,
                  const QStringList& disabledCommands)
{
    const QString command = QStringLiteral("completion");
    if (!output.field.isEmpty()) {
        return failUsage(command, QStringLiteral("prints text, which has no --field"));
    }
    const char* const script = scriptFor(args.value(0));
    if (script && args.size() == 1) {
        const QString name = programName();
        if (!isProgram(name)) {
            return failUsage(command, QStringLiteral("'%1' is no name of a program, so it has no script").arg(name));
        }
        static const QRegularExpression other(QStringLiteral("[^A-Za-z0-9_]"));
        QString function = name;
        function.replace(other, QStringLiteral("_"));
        if (output.quiet) {
            return ExitSuccess;
        }
        QTextStream out(stdout);
        out << QString::fromUtf8(script)
                   .replace(QLatin1String("@NAME@"), name)
                   .replace(QLatin1String("@FUNCTION@"), function);
        return isWritten(out) ? ExitSuccess : failOutput(command);
    }

    // The scripts call this form.
    const QString shell = args.value(1);
    if (args.value(0) != QLatin1String("--candidates") || !scriptFor(shell) || args.value(2) != QLatin1String("--")
        || args.size() < 4) {
        return failUsage(command, QStringLiteral("expects bash, zsh or fish"));
    }
    CompletionRequest request;
    request.socketPath = socketPath;
    request.disabledCommands = disabledCommands;
    request.isInHost = !isProgram(programName());
    request.words = args.mid(3);
    request.current = request.words.takeLast();
    if (shell == QLatin1String("bash")) {
        // The line up to the cursor, and the part that readline replaces.
        const LineWords line = readLineWords(request.words.value(0));
        const QString replaced = std::exchange(request.current, QString());
        request.words = line.words;
        if (line.endsInWord) {
            request.current = request.words.takeLast();
        }
        if (request.words.isEmpty()) {
            return ExitSuccess; // the cursor is on the name of the program
        }
        request.words.removeFirst();
        return printCandidates(command, forBash(completionCandidates(request), line, request.current, replaced));
    }
    if (shell == QLatin1String("fish")) {
        // The word as it stands on the line.
        request.current = readLineWords(request.current).words.value(0);
    }
    return printCandidates(command, completionCandidates(request));
}

} // namespace PhosphorIpcCli
