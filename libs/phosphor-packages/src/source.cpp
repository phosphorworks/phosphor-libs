// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/Source.h>

#include <QLatin1StringView>
#include <QStringView>
#include <QUrl>

#include <algorithm>
#include <array>

namespace PhosphorPackages {

namespace {
bool archiveName(const QString& path) noexcept
{
    static constexpr std::array<QLatin1StringView, 7> Suffixes = {
        QLatin1StringView(".tar"),    QLatin1StringView(".tar.gz"),  QLatin1StringView(".tgz"),
        QLatin1StringView(".tar.xz"), QLatin1StringView(".tar.zst"), QLatin1StringView(".tar.bz2"),
        QLatin1StringView(".zip"),
    };
    const QStringView view(path);
    for (const QLatin1StringView s : Suffixes) {
        if (view.endsWith(s))
            return true;
    }
    return false;
}

bool isAsciiAlphaNum(char16_t ch) noexcept
{
    return (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z') || (ch >= u'0' && ch <= u'9');
}

bool parseGitHubShorthand(QStringView rest, QStringView& owner, QStringView& repo) noexcept
{
    const qsizetype slash = rest.indexOf(QLatin1Char('/'));
    if (slash < 1 || slash > 39 || rest.indexOf(QLatin1Char('/'), slash + 1) >= 0)
        return false;
    owner = rest.sliced(0, slash);
    repo = rest.sliced(slash + 1);
    if (repo.isEmpty() || repo.size() > 100)
        return false;
    if (!isAsciiAlphaNum(owner.at(0).unicode()))
        return false;
    for (qsizetype i = 1; i < owner.size(); ++i) {
        const char16_t ch = owner.at(i).unicode();
        if (!isAsciiAlphaNum(ch) && ch != u'-')
            return false;
    }
    for (qsizetype i = 0; i < repo.size(); ++i) {
        const char16_t ch = repo.at(i).unicode();
        if (!isAsciiAlphaNum(ch) && ch != u'_' && ch != u'.' && ch != u'-')
            return false;
    }
    if (repo == QLatin1StringView(".") || repo == QLatin1StringView("..") || repo.endsWith(QLatin1StringView(".git")))
        return false;
    return true;
}

void appendAsciiLower(QString& out, QStringView text)
{
    for (const QChar c : text) {
        const char16_t ch = c.unicode();
        out.append(ch >= u'A' && ch <= u'Z' ? QChar(char16_t(ch + (u'a' - u'A'))) : c);
    }
}

/// A URL that git and the download take as it is: https with a host, or a
/// file URL with an absolute path, and no character that a shell or git
/// would read in another way.
bool usable(const QUrl& url)
{
    if (!url.isValid() || !url.userInfo().isEmpty() || url.hasFragment())
        return false;
    if (url.scheme() == QLatin1String("https"))
        return !url.host().isEmpty();
    if (url.scheme() == QLatin1String("file"))
        return url.host().isEmpty() && url.path().startsWith(QLatin1Char('/'));
    return false;
}
} // namespace

std::optional<Source> Source::parse(const QString& spec, QString* error)
{
    const auto fail = [&](const QString& why) -> std::optional<Source> {
        if (error)
            *error = QStringLiteral("the source \"%1\" %2").arg(spec.left(128), why);
        return std::nullopt;
    };
    if (spec.isEmpty() || spec.size() > 512 || std::any_of(spec.cbegin(), spec.cend(), [](QChar c) {
            return c.unicode() <= 0x20 || c.unicode() == 0x7f;
        }))
        return fail(QStringLiteral("must be 1 to 512 characters with no spaces or control characters"));
    Source source;
    source.spec = spec;
    const QStringView specView(spec);
    if (specView.startsWith(QLatin1StringView("gh:"))) {
        QStringView owner;
        QStringView repo;
        if (!parseGitHubShorthand(specView.sliced(3), owner, repo))
            return fail(QStringLiteral("must be gh:OWNER/REPOSITORY"));
        source.kind = Kind::Git;
        // GitHub names are not case-sensitive: one spelling for each.
        static constexpr QLatin1StringView Prefix("https://github.com/");
        static constexpr QLatin1StringView Suffix(".git");
        source.url.reserve(Prefix.size() + owner.size() + 1 + repo.size() + Suffix.size());
        source.url.append(Prefix);
        appendAsciiLower(source.url, owner);
        source.url.append(QLatin1Char('/'));
        appendAsciiLower(source.url, repo);
        source.url.append(Suffix);
        return source;
    }
    if (specView.startsWith(QLatin1StringView("git+"))) {
        const QUrl url(spec.mid(4), QUrl::StrictMode);
        if (!usable(url))
            return fail(QStringLiteral("must be git+https://HOST/PATH or git+file:///PATH"));
        source.kind = Kind::Git;
        source.url = url.toString(QUrl::FullyEncoded);
        return source;
    }
    const QUrl url(spec, QUrl::StrictMode);
    if (url.scheme() == QLatin1String("http"))
        return fail(QStringLiteral("uses plain HTTP. Use HTTPS"));
    if (!usable(url) || url.hasQuery() || !archiveName(url.path()))
        return fail(
            QStringLiteral("is not gh:OWNER/REPOSITORY, a git+ URL, or an https or file URL of a .tar, "
                           ".tar.gz, .tgz, .tar.xz, .tar.zst, .tar.bz2 or .zip archive"));
    source.kind = Kind::Archive;
    source.url = url.toString(QUrl::FullyEncoded);
    return source;
}

} // namespace PhosphorPackages
