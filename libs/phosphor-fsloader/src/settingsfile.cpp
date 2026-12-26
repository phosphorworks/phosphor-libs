// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/SettingsFile.h>

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>

#include <algorithm>
#include <cctype>
#include <optional>

namespace PhosphorFsLoader {

namespace {

/// The translation context of this file. lupdate finds the texts through it.
struct Text
{
    Q_DECLARE_TR_FUNCTIONS(PhosphorFsLoader::SettingsFile)
};

constexpr QByteArrayView kByteOrderMark("\xef\xbb\xbf");
constexpr QByteArrayView kNoBreakSpace("\xc2\xa0");

/// Finds the first mistake in a text that the JSON reader of Qt refused.
class MistakeScan
{
public:
    explicit MistakeScan(const QByteArray& text)
        : m_text(text)
    {
    }

    /// No value when the scan finds no mistake that it knows.
    std::optional<SettingsFileMistake> run()
    {
        if (m_text.startsWith(kByteOrderMark)) {
            m_at = kByteOrderMark.size();
        }
        skipSpace();
        if (isComment()) {
            return commentMistake();
        }
        if (isNoBreakSpace(m_at)) {
            return noBreakSpaceMistake();
        }
        if (peek() != '{') {
            return mistake(m_at, Text::tr("the settings must be between { and }"));
        }
        while (true) {
            skipSpace();
            if (m_at >= m_text.size()) {
                return atEnd();
            }
            if (isComment()) {
                return isInOpenString() ? missingMark(m_lastString.start) : commentMistake();
            }
            if (isNoBreakSpace(m_at)) {
                return noBreakSpaceMistake();
            }
            std::optional<SettingsFileMistake> found;
            switch (m_expected) {
            case Expected::FirstName:
            case Expected::Name:
                found = readName();
                break;
            case Expected::Colon:
                found = readColon();
                break;
            case Expected::Value:
            case Expected::FirstItem:
            case Expected::Item:
                found = readValue();
                break;
            case Expected::CommaOrEnd:
                found = readCommaOrEnd();
                break;
            case Expected::Nothing:
                found = afterTheEnd();
                break;
            }
            if (found) {
                return found;
            }
        }
    }

    /// Where run() found its mistake.
    qsizetype mistakeOffset() const
    {
        return m_mistakeAt;
    }

    int lineOf(qsizetype offset) const
    {
        const auto end = m_text.cbegin() + std::clamp(offset, qsizetype(0), m_text.size());
        return 1 + int(std::count(m_text.cbegin(), end, '\n'));
    }

private:
    enum class Expected : unsigned char {
        FirstName, ///< after {
        Name, ///< after a comma in an object
        Colon,
        Value, ///< after a colon, or the object of the file
        FirstItem, ///< after [
        Item, ///< after a comma in a list
        CommaOrEnd,
        Nothing, ///< after the end of the object of the file
    };

    static bool isSpace(char c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }
    static bool isClosing(char c)
    {
        return c == '}' || c == ']';
    }

    char peek(qsizetype ahead = 0) const
    {
        return m_at + ahead < m_text.size() ? m_text.at(m_at + ahead) : '\0';
    }

    void skipSpace()
    {
        while (m_at < m_text.size() && isSpace(m_text.at(m_at))) {
            ++m_at;
        }
    }

    /// The scan read a part up to @p end.
    void accept(qsizetype end, Expected next)
    {
        m_at = end;
        m_lastEnd = end - 1;
        m_expected = next;
    }

    SettingsFileMistake mistake(qsizetype offset, const QString& reason)
    {
        m_mistakeAt = offset;
        return {lineOf(offset), reason};
    }

    bool isComment() const
    {
        // "#3daee9" as a value is a color without its quotation marks.
        const bool isValueNext =
            m_expected == Expected::Value || m_expected == Expected::FirstItem || m_expected == Expected::Item;
        if (peek() == '#' && isValueNext && !m_open.isEmpty() && isColor()) {
            return false;
        }
        return peek() == '#' || (peek() == '/' && (peek(1) == '/' || peek(1) == '*'));
    }

    /// A word such as "#3daee9" that is alone up to the next part or the end of the line, also with a wrong number
    /// of digits. "#disabled" and "#add more" are comments.
    bool isColor() const
    {
        qsizetype digits = 0;
        while (std::isxdigit(static_cast<unsigned char>(peek(1 + digits)))) {
            ++digits;
        }
        if (digits < 3 || digits > 8) {
            return false;
        }
        const auto rest = QByteArrayView(m_text).sliced(m_at + 1 + digits);
        const auto next = std::ranges::find_if_not(rest, [](char c) {
            return c == ' ' || c == '\t';
        });
        return next == rest.end() || QByteArrayView(",:}]\"/#\r\n").contains(*next);
    }

    bool isNoBreakSpace(qsizetype at) const
    {
        return QByteArrayView(m_text).sliced(at).startsWith(kNoBreakSpace);
    }

    /// A text from a web page can have it, and it looks like a space.
    SettingsFileMistake noBreakSpaceMistake()
    {
        return mistake(m_at, Text::tr("a no-break space is not allowed, use a normal space"));
    }

    SettingsFileMistake commentMistake()
    {
        return mistake(m_at, Text::tr("a comment is not allowed"));
    }

    SettingsFileMistake missingEnd()
    {
        return mistake(m_lastEnd, Text::tr("a closing %1 is missing").arg(QLatin1Char(m_open.back())));
    }

    SettingsFileMistake extraComma(qsizetype offset)
    {
        return mistake(offset, Text::tr("there is an extra comma"));
    }

    SettingsFileMistake extraEnd(qsizetype offset)
    {
        return mistake(offset, Text::tr("there is an extra %1").arg(QLatin1Char(m_text.at(offset))));
    }

    /// How many brackets of this kind have no end in the whole text. Less than 0: some closing ones are too many.
    /// Brackets in strings do not count.
    qsizetype openCount(char closing) const
    {
        const char opening = closing == '}' ? '{' : '[';
        qsizetype count = 0;
        bool isInString = false;
        for (qsizetype i = 0; i < m_text.size(); ++i) {
            const char c = m_text.at(i);
            if (c == '"') {
                isInString = !isInString;
            } else if (isInString) {
                i += c == '\\' ? 1 : 0;
            } else if (c == opening) {
                ++count;
            } else if (c == closing) {
                --count;
            }
        }
        return count;
    }

    /// The next part is a closing bracket, but not the one that the open object or list needs. It is one too many only
    /// when the text has too many of its kind and enough of the needed one. Else the needed one is missing, because
    /// nobody must remove a bracket that the text needs.
    SettingsFileMistake wrongEnd()
    {
        const bool isExtra = openCount(peek()) < 0 && openCount(m_open.back()) <= 0;
        return isExtra ? extraEnd(m_at) : missingEnd();
    }

    SettingsFileMistake afterTheEnd()
    {
        if (isClosing(peek())) {
            return extraEnd(m_at);
        }
        if (peek() != ',') {
            return mistake(m_at, Text::tr("there is text after the last }"));
        }
        // With more settings after the comma, the } before it is the mistake.
        const bool isLast = QByteArrayView(m_text).sliced(m_at + 1).trimmed().isEmpty();
        return isLast ? extraComma(m_at) : extraEnd(m_lastEnd);
    }

    /// The next part touches the last string, which ends as a string without its closing mark does. In
    /// {"font: "Noto"} the string "font: " ends at the first mark of the next string.
    bool isAfterOpenString() const
    {
        if (m_lastString.end != m_lastEnd + 1 || m_at != m_lastString.end) {
            return false;
        }
        const auto content =
            QByteArrayView(m_text).sliced(m_lastString.start + 1, m_lastString.end - m_lastString.start - 2).trimmed();
        return !content.isEmpty() && QByteArrayView(":,{[").contains(content.back());
    }

    /// The # or // after the last string is the start of the next string, as in {"accent: "#3daee9"}, and no comment.
    bool isInOpenString() const
    {
        const auto rest = QByteArrayView(m_text).sliced(m_at);
        const auto lineEnd = rest.indexOf('\n');
        return isAfterOpenString() && rest.first(lineEnd < 0 ? rest.size() : lineEnd).contains('"');
    }

    /// The mistake is a part that is missing after the last one.
    SettingsFileMistake missingAfterLast(const QString& reason)
    {
        return isAfterOpenString() ? missingMark(m_lastString.start) : mistake(m_lastEnd, reason);
    }

    SettingsFileMistake missingMark(qsizetype start)
    {
        return mistake(start, Text::tr("a closing quotation mark is missing"));
    }

    std::optional<SettingsFileMistake> atEnd()
    {
        if (m_open.isEmpty()) {
            return std::nullopt;
        }
        if (m_expected == Expected::Colon) {
            return mistake(m_lastEnd, Text::tr("a colon is missing"));
        }
        if (m_expected == Expected::Value) {
            return mistake(m_lastEnd, Text::tr("a value is missing"));
        }
        return missingEnd();
    }

    void open(char closing, Expected next)
    {
        m_open.append(closing);
        accept(m_at + 1, next);
    }

    void close()
    {
        m_open.chop(1);
        accept(m_at + 1, m_open.isEmpty() ? Expected::Nothing : Expected::CommaOrEnd);
    }

    std::optional<SettingsFileMistake> readString(Expected next)
    {
        const qsizetype start = m_at;
        bool hasLineBreak = false;
        for (qsizetype i = m_at + 1; i < m_text.size(); ++i) {
            const char c = m_text.at(i);
            if (c == '"') {
                accept(i + 1, next);
                m_lastString = {.start = start, .end = i + 1};
                if (!hasLineBreak) {
                    return std::nullopt;
                }
                // The reader of Qt takes a line break as a part of the string. But when no text can follow here, this
                // is the first mark of the next string, and the closing mark is missing.
                skipSpace();
                if (m_at < m_text.size() && QByteArrayView(",:}]").contains(m_text.at(m_at))) {
                    return std::nullopt;
                }
                break;
            }
            hasLineBreak = hasLineBreak || c == '\n';
            if (c != '\\') {
                continue;
            }
            ++i;
            if (i < m_text.size() && m_text.at(i) == 'u') {
                const QByteArray digits = m_text.mid(i + 1, 4);
                if (digits.size() < 4 || !std::ranges::all_of(digits, [](char d) {
                        return (d >= '0' && d <= '9') || (d >= 'a' && d <= 'f') || (d >= 'A' && d <= 'F');
                    })) {
                    return mistake(i, Text::tr("\\u needs four digits from 0 to F"));
                }
            }
        }
        return missingMark(start);
    }

    std::optional<SettingsFileMistake> readName()
    {
        const char c = peek();
        if (c == '"') {
            return readString(Expected::Colon);
        }
        if (c == '}') {
            if (m_expected == Expected::Name) {
                return extraComma(m_lastEnd);
            }
            close();
            return std::nullopt;
        }
        if (c == ',') {
            return extraComma(m_at);
        }
        if (c == ']') {
            return wrongEnd();
        }
        if (c == ':') {
            return mistake(m_at, Text::tr("a name is missing"));
        }
        return mistake(m_at, Text::tr("a name must be in double quotation marks"));
    }

    std::optional<SettingsFileMistake> readColon()
    {
        if (peek() != ':') {
            return missingAfterLast(Text::tr("a colon is missing"));
        }
        accept(m_at + 1, Expected::Value);
        return std::nullopt;
    }

    std::optional<SettingsFileMistake> readValue()
    {
        const char c = peek();
        if (c == '{') {
            open('}', Expected::FirstName);
            return std::nullopt;
        }
        if (c == '[') {
            open(']', Expected::FirstItem);
            return std::nullopt;
        }
        if (c == '"') {
            return readString(Expected::CommaOrEnd);
        }
        if (c == ']' && m_expected == Expected::FirstItem) {
            close();
            return std::nullopt;
        }
        if (isClosing(c) || c == ',') {
            if (m_expected == Expected::Value) {
                return mistake(m_lastEnd, Text::tr("a value is missing"));
            }
            if (c == ',') {
                return extraComma(m_at);
            }
            return m_expected == Expected::Item ? extraComma(m_lastEnd) : wrongEnd();
        }
        if (c == '\'' || c == '#') {
            return mistake(m_at, Text::tr("a text must be in double quotation marks"));
        }
        qsizetype end = m_at;
        // A slash is a part of the word, such as in 16/9, when it starts no comment.
        const auto startsComment = [this](qsizetype at) {
            const auto text = QByteArrayView(m_text).sliced(at);
            return text.startsWith("//") || text.startsWith("/*");
        };
        while (end < m_text.size() && !isSpace(m_text.at(end)) && !QByteArrayView(",:{}[]\"#").contains(m_text.at(end))
               && !startsComment(end) && !isNoBreakSpace(end)) {
            ++end;
        }
        // Only a name has a colon after it, so this is a value such as 12:30.
        const bool hasColon = end < m_text.size() && m_text.at(end) == ':';
        const QByteArray word = m_text.mid(m_at, end - m_at);
        bool isNumber = false;
        word.toDouble(&isNumber);
        // The reader of Qt takes less than toDouble(): no "+1", "01", "nan" or "inf".
        const QByteArrayView digits = QByteArrayView(word).sliced(word.startsWith('-') ? 1 : 0);
        const auto isDigit = [&digits](qsizetype at) {
            return at < digits.size() && digits.at(at) >= '0' && digits.at(at) <= '9';
        };
        const bool isFaultyNumber = (!isDigit(0) && !digits.startsWith('.')) || (digits.startsWith('0') && isDigit(1));
        const bool isWord = word == "true" || word == "false" || word == "null";
        if (hasColon || (!isWord && (!isNumber || isFaultyNumber))) {
            return mistake(m_at, Text::tr("a value is not valid"));
        }
        accept(end, Expected::CommaOrEnd);
        return std::nullopt;
    }

    std::optional<SettingsFileMistake> readCommaOrEnd()
    {
        const char c = peek();
        if (c == ',') {
            accept(m_at + 1, m_open.back() == '}' ? Expected::Name : Expected::Item);
            return std::nullopt;
        }
        if (c == m_open.back()) {
            close();
            return std::nullopt;
        }
        if (isClosing(c)) {
            return wrongEnd();
        }
        // The line where the comma goes, which is not the line of the next part.
        return missingAfterLast(Text::tr("a comma is missing"));
    }

    const QByteArray& m_text;
    qsizetype m_at = 0;
    /// The last character that the scan read as a part of the document.
    qsizetype m_lastEnd = 0;
    /// The last string with its two marks. `end` is the offset after it.
    struct
    {
        qsizetype start = 0;
        qsizetype end = 0;
    } m_lastString;
    qsizetype m_mistakeAt = 0;
    /// The closing brackets that the open objects and lists need.
    QByteArray m_open;
    Expected m_expected = Expected::Value;
};

} // namespace

std::expected<QJsonObject, SettingsFileMistake> parseSettings(const QByteArray& text)
{
    const QByteArrayView body =
        QByteArrayView(text).sliced(text.startsWith(kByteOrderMark) ? kByteOrderMark.size() : 0);
    if (body.trimmed().isEmpty()) {
        return std::unexpected(SettingsFileMistake{0, Text::tr("the file is empty")});
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(text, &error);
    if (error.error == QJsonParseError::NoError && document.isObject()) {
        return document.object();
    }
    MistakeScan scan(text);
    const auto mistake = scan.run();
    // The scan does not check the characters.
    const bool isCharacterFirst =
        error.error == QJsonParseError::IllegalUTF8String && error.offset <= scan.mistakeOffset();
    if (mistake && !isCharacterFirst) {
        return std::unexpected(*mistake);
    }
    QString reason;
    switch (error.error) {
    case QJsonParseError::IllegalUTF8String:
        reason = Text::tr("a character is not valid UTF-8");
        break;
    case QJsonParseError::DeepNesting:
        reason = Text::tr("there are too many levels of brackets");
        break;
    default:
        reason = Text::tr("the text is not valid JSON");
        break;
    }
    return std::unexpected(SettingsFileMistake{scan.lineOf(error.offset), reason});
}

std::expected<QJsonObject, SettingsFileMistake> readSettingsFile(const QString& path)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        return std::unexpected(SettingsFileMistake{0, Text::tr("the file does not exist")});
    }
    // An open of a FIFO can wait forever.
    if (!info.isFile()) {
        return std::unexpected(SettingsFileMistake{0, Text::tr("it is not a file")});
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(SettingsFileMistake{0, Text::tr("the file cannot be opened")});
    }
    const QByteArray text = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        return std::unexpected(SettingsFileMistake{0, Text::tr("the file cannot be read")});
    }
    return parseSettings(text);
}

QString settingsFileMessageTitle()
{
    return Text::tr("Mistake in a settings file");
}

QString settingsFileMessage(const QString& path, const SettingsFileMistake& mistake, SettingsFallback fallback)
{
    const QString name = QFileInfo(path).fileName();
    const QString end = fallback == SettingsFallback::Current ? Text::tr("Keeping the current settings.")
                                                              : Text::tr("Using the defaults.");
    if (mistake.line <= 0) {
        //: %1 is a file name, %2 the reason, %3 what the program does ("Keeping the current settings.")
        return Text::tr("%1: %2. %3").arg(name, mistake.reason, end);
    }
    //: %1 is a file name, %2 a line number, %3 the reason, %4 what the program does
    return Text::tr("%1, line %2: %3. %4").arg(name, QString::number(mistake.line), mistake.reason, end);
}

namespace {

/// What the program does about wrong values.
QString fallbackText(SettingsFallback fallback, bool isOne)
{
    switch (fallback) {
    case SettingsFallback::Current:
        return isOne ? Text::tr("Keeping the current value.") : Text::tr("Keeping the current values.");
    case SettingsFallback::LeftOut:
        //: An entry of a list, such as a rule.
        return isOne ? Text::tr("Leaving it out.") : Text::tr("Leaving them out.");
    case SettingsFallback::Defaults:
        break;
    }
    return isOne ? Text::tr("Using the default.") : Text::tr("Using the defaults.");
}

} // namespace

QString settingsFileMessage(const QString& path, const QStringList& reasons, SettingsFallback fallback)
{
    if (reasons.isEmpty()) {
        return {};
    }
    const QString name = QFileInfo(path).fileName();
    if (reasons.size() == 1) {
        //: %1 is a file name, %2 the reason, %3 what the program does ("Keeping the current value.")
        return Text::tr("%1: %2. %3", "wrong value").arg(name, reasons.constFirst(), fallbackText(fallback, true));
    }
    // A program without a translation shows the source text, which has no plural forms.
    const int others = int(reasons.size() - 1);
    const QString more = others == 1 ? Text::tr("1 more mistake.") : Text::tr("%n more mistakes.", nullptr, others);
    //: %1 is a file name, %2 the first reason, %3 "2 more mistakes.", %4 what the program does
    return Text::tr("%1: %2. %3 %4").arg(name, reasons.constFirst(), more, fallbackText(fallback, false));
}

} // namespace PhosphorFsLoader
