// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/ReleaseNotes.h>

#include <PhosphorFsLoader/FileLimits.h>
#include <PhosphorFsLoader/SchemaValidator.h>

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonParseError>
#include <QtCore/QLoggingCategory>
#include <QtCore/QSaveFile>
#include <QtCore/QVariantMap>
#include <QtCore/QVersionNumber>

#include <algorithm>
#include <utility>

static void initPhosphorFsLoaderSchemaResources()
{
    Q_INIT_RESOURCE(phosphorfsloader_schemas);
}

namespace PhosphorFsLoader {

namespace {

Q_LOGGING_CATEGORY(lcReleaseNotes, "phosphorfsloader.releasenotes", QtInfoMsg)

constexpr QFileDevice::Permissions kOwnerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
constexpr QFileDevice::Permissions kOwnerFolder = kOwnerOnly | QFileDevice::ExeOwner;
constexpr qint64 kMaxStateFileBytes = 64 * 1024;

constexpr bool isAsciiDigit(char16_t u)
{
    return u >= u'0' && u <= u'9';
}

constexpr bool isSemVerIdentChar(char16_t u)
{
    return isAsciiDigit(u) || (u >= u'A' && u <= u'Z') || (u >= u'a' && u <= u'z') || u == u'-';
}

bool isAllAsciiDigits(QStringView text)
{
    if (text.isEmpty()) {
        return false;
    }
    for (const QChar ch : text) {
        if (!isAsciiDigit(ch.unicode())) {
            return false;
        }
    }
    return true;
}

bool splitValidatedDotIdentifiers(QStringView text, QList<QStringView>* outIdentifiers)
{
    if (text.isEmpty()) {
        return false;
    }
    qsizetype start = 0;
    while (start <= text.size()) {
        const qsizetype dot = text.indexOf(u'.', start);
        const qsizetype end = dot < 0 ? text.size() : dot;
        const QStringView ident = text.sliced(start, end - start);
        if (ident.isEmpty()) {
            return false;
        }
        for (const QChar ch : ident) {
            if (!isSemVerIdentChar(ch.unicode())) {
                return false;
            }
        }
        if (outIdentifiers) {
            outIdentifiers->append(ident);
        }
        if (dot < 0) {
            break;
        }
        start = dot + 1;
    }
    return true;
}

struct ParsedSemVer
{
    QVersionNumber core;
    QList<QStringView> prerelease;
    bool valid = false;
};

ParsedSemVer parseSemVer(QStringView text)
{
    ParsedSemVer result;
    if (text.isEmpty()) {
        return result;
    }

    // Parse dot-separated non-negative integer segments up to '-', '+' or end.
    qsizetype pos = 0;
    QList<int> segments;
    while (true) {
        const qsizetype segStart = pos;
        while (pos < text.size() && isAsciiDigit(text.at(pos).unicode())) {
            ++pos;
        }
        if (pos == segStart) {
            return result;
        }
        bool ok = false;
        const int value = text.sliced(segStart, pos - segStart).toInt(&ok);
        if (!ok || value < 0) {
            return result;
        }
        segments.append(value);
        if (pos == text.size()) {
            break;
        }
        const char16_t ch = text.at(pos).unicode();
        if (ch == u'.') {
            ++pos;
            continue;
        }
        if (ch == u'-' || ch == u'+') {
            break;
        }
        return result;
    }

    if (pos < text.size() && text.at(pos) == u'-') {
        const qsizetype preStart = pos + 1;
        const qsizetype plusPos = text.indexOf(u'+', preStart);
        const QStringView preView = plusPos < 0 ? text.sliced(preStart) : text.sliced(preStart, plusPos - preStart);
        if (!splitValidatedDotIdentifiers(preView, &result.prerelease)) {
            return result;
        }
        pos = plusPos < 0 ? text.size() : plusPos;
    }

    if (pos < text.size() && text.at(pos) == u'+') {
        const QStringView buildView = text.sliced(pos + 1);
        if (!splitValidatedDotIdentifiers(buildView, nullptr)) {
            return result;
        }
        pos = text.size();
    }

    if (pos != text.size()) {
        return result;
    }
    result.core = QVersionNumber(segments);
    result.valid = !result.core.isNull();
    return result;
}

int compareNumericIdentifier(QStringView a, QStringView b)
{
    auto stripLeadingZeros = [](QStringView s) {
        qsizetype i = 0;
        while (i + 1 < s.size() && s.at(i) == u'0') {
            ++i;
        }
        return s.sliced(i);
    };
    const QStringView na = stripLeadingZeros(a);
    const QStringView nb = stripLeadingZeros(b);
    if (na.size() != nb.size()) {
        return na.size() < nb.size() ? -1 : 1;
    }
    const int lex = na.compare(nb);
    return lex < 0 ? -1 : (lex > 0 ? 1 : 0);
}

int compareParsedSemVer(const ParsedSemVer& a, const ParsedSemVer& b)
{
    if (a.valid != b.valid) {
        return a.valid ? 1 : -1;
    }
    if (!a.valid) {
        return 0;
    }
    const int coreCmp = QVersionNumber::compare(a.core, b.core);
    if (coreCmp != 0) {
        return coreCmp < 0 ? -1 : 1;
    }
    // SemVer 2.0.0: a normal release outranks a pre-release of the same core.
    const bool aPre = !a.prerelease.isEmpty();
    const bool bPre = !b.prerelease.isEmpty();
    if (!aPre && !bPre) {
        return 0;
    }
    if (!aPre) {
        return 1;
    }
    if (!bPre) {
        return -1;
    }
    const qsizetype count = std::min(a.prerelease.size(), b.prerelease.size());
    for (qsizetype i = 0; i < count; ++i) {
        const QStringView ai = a.prerelease.at(i);
        const QStringView bi = b.prerelease.at(i);
        if (ai == bi) {
            continue;
        }
        const bool aNum = isAllAsciiDigits(ai);
        const bool bNum = isAllAsciiDigits(bi);
        if (aNum && bNum) {
            const int numCmp = compareNumericIdentifier(ai, bi);
            if (numCmp != 0) {
                return numCmp;
            }
            continue;
        }
        if (aNum != bNum) {
            return aNum ? -1 : 1;
        }
        const int lex = ai.compare(bi);
        return lex < 0 ? -1 : 1;
    }
    if (a.prerelease.size() != b.prerelease.size()) {
        return a.prerelease.size() < b.prerelease.size() ? -1 : 1;
    }
    return 0;
}

bool isStrictlyNewer(QStringView candidate, QStringView baseline)
{
    const ParsedSemVer cand = parseSemVer(candidate);
    const ParsedSemVer base = parseSemVer(baseline);
    return cand.valid && base.valid && compareParsedSemVer(cand, base) > 0;
}

const SchemaValidator& releaseNotesValidator()
{
    static const SchemaValidator validator = []() {
        initPhosphorFsLoaderSchemaResources();
        return SchemaValidator::fromResource(QStringLiteral(":/phosphor/schemas/whatsnew.schema.json"),
                                             lcReleaseNotes());
    }();
    return validator;
}

bool readStateObject(const QString& stateFilePath, const QLoggingCategory& lc, QString* lastSeen, QString* lastNotified)
{
    QFile file(stateFilePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lc) << "could not read release notes state" << stateFilePath << ":" << file.errorString();
        return false;
    }
    const QByteArray raw = file.read(kMaxStateFileBytes + 1);
    if (raw.size() > kMaxStateFileBytes) {
        qCWarning(lc) << "ignoring oversized release notes state file" << stateFilePath;
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lc) << "ignoring unreadable release notes state file" << stateFilePath;
        return false;
    }
    const QJsonObject obj = doc.object();
    *lastSeen = obj.value(QLatin1String("lastSeenVersion")).toString();
    *lastNotified = obj.value(QLatin1String("lastNotifiedVersion")).toString();
    return true;
}

} // namespace

bool isValidReleaseVersion(QStringView text)
{
    return parseSemVer(text).valid;
}

int compareReleaseVersions(QStringView lhs, QStringView rhs)
{
    return compareParsedSemVer(parseSemVer(lhs), parseSemVer(rhs));
}

ReleaseNotesLoadResult loadReleaseNotes(const QString& filePath, const QString& appVersion,
                                        const QLoggingCategory* category)
{
    const QLoggingCategory& lc = category ? *category : lcReleaseNotes();
    ReleaseNotesLoadResult result;

    if (filePath.isEmpty()) {
        qCWarning(lc) << "release notes path is empty";
        result.failed = true;
        return result;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lc) << "release notes missing or unreadable at" << filePath << ":" << file.errorString();
        result.failed = true;
        return result;
    }

    const QByteArray raw = file.read(kMaxJsonFileBytes + 1);
    if (raw.size() > kMaxJsonFileBytes) {
        qCWarning(lc) << "release notes file exceeds size limit at" << filePath;
        result.failed = true;
        return result;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lc) << "release notes are not valid JSON at offset" << parseError.offset << ":"
                      << parseError.errorString();
        result.failed = true;
        return result;
    }

    if (const auto errors = releaseNotesValidator().validate(doc.object())) {
        qCWarning(lc) << "release notes failed schema validation:" << filePath;
        logSchemaErrors(lc, *errors);
        result.failed = true;
        return result;
    }

    const ParsedSemVer cap = parseSemVer(appVersion);
    const QJsonArray releasesArray = doc.object().value(QLatin1String("releases")).toArray();
    result.releases.reserve(releasesArray.size());
    for (const QJsonValue& value : releasesArray) {
        const QJsonObject obj = value.toObject();
        const QString version = obj.value(QLatin1String("version")).toString();
        const ParsedSemVer parsed = parseSemVer(version);
        if (!parsed.valid) {
            continue;
        }
        if (cap.valid && compareParsedSemVer(parsed, cap) > 0) {
            continue;
        }

        ReleaseEntry entry;
        entry.version = version;
        entry.date = obj.value(QLatin1String("date")).toString();

        const QJsonArray notesArray = obj.value(QLatin1String("notes")).toArray();
        QList<ReleaseNoteBlock> announcements;
        QList<ReleaseNoteBlock> plainNotes;
        for (const QJsonValue& n : notesArray) {
            const QJsonObject noteObj = n.toObject();
            ReleaseNoteBlock block;
            block.kind = noteObj.value(QLatin1String("kind")).toString();
            block.title = noteObj.value(QLatin1String("title")).toString();
            const QJsonArray paragraphs = noteObj.value(QLatin1String("paragraphs")).toArray();
            block.paragraphs.reserve(paragraphs.size());
            for (const QJsonValue& p : paragraphs) {
                const QString text = p.toString();
                if (!text.isEmpty()) {
                    block.paragraphs.append(text);
                }
            }
            if (block.paragraphs.isEmpty() && block.title.isEmpty()) {
                continue;
            }
            if (block.kind == QLatin1String("announcement")) {
                announcements.append(std::move(block));
            } else {
                plainNotes.append(std::move(block));
            }
        }
        entry.notes = std::move(announcements);
        entry.notes.append(std::move(plainNotes));

        const QJsonArray highlights = obj.value(QLatin1String("highlights")).toArray();
        entry.highlights.reserve(highlights.size());
        for (const QJsonValue& h : highlights) {
            const QString text = h.toString();
            if (!text.isEmpty()) {
                entry.highlights.append(text);
            }
        }
        result.releases.append(std::move(entry));
    }

    std::stable_sort(result.releases.begin(), result.releases.end(), [](const ReleaseEntry& a, const ReleaseEntry& b) {
        const int cmp = compareReleaseVersions(a.version, b.version);
        if (cmp != 0) {
            return cmp > 0;
        }
        if (a.date != b.date) {
            return a.date > b.date;
        }
        return a.version > b.version;
    });

    return result;
}

QVariantList releaseNotesToVariantList(const QList<ReleaseEntry>& releases, const QString& baselineSeenVersion,
                                       const QString& appName)
{
    const ParsedSemVer baseline = parseSemVer(baselineSeenVersion);
    QVariantList list;
    list.reserve(releases.size());
    for (const ReleaseEntry& release : releases) {
        QVariantMap entry;
        entry.insert(QStringLiteral("version"), release.version);
        entry.insert(QStringLiteral("date"), release.date);
        if (!release.notes.isEmpty()) {
            QVariantList notesList;
            notesList.reserve(release.notes.size());
            for (const ReleaseNoteBlock& note : release.notes) {
                QVariantMap noteMap;
                noteMap.insert(QStringLiteral("kind"), note.kind);
                if (!note.title.isEmpty()) {
                    noteMap.insert(QStringLiteral("title"), note.title);
                }
                noteMap.insert(QStringLiteral("paragraphs"), note.paragraphs);
                notesList.append(noteMap);
            }
            entry.insert(QStringLiteral("notes"), notesList);
        }
        entry.insert(QStringLiteral("highlights"), release.highlights);
        const ParsedSemVer releaseVer = parseSemVer(release.version);
        entry.insert(QStringLiteral("unseen"),
                     releaseVer.valid && baseline.valid && compareParsedSemVer(releaseVer, baseline) > 0);
        if (!appName.isEmpty()) {
            entry.insert(QStringLiteral("name"), appName);
        }
        list.append(entry);
    }
    return list;
}

ReleaseNotesStore::ReleaseNotesStore(ReleaseNotesStoreOptions options, QObject* parent)
    : QObject(parent)
    , m_stateFilePath(std::move(options.stateFilePath))
    , m_appName(std::move(options.appName))
    , m_category(options.category)
{
    ReleaseNotesLoadResult loaded = loadReleaseNotes(options.releaseFilePath, options.appVersion, m_category);
    m_entries = std::move(loaded.releases);
    m_failed = loaded.failed;
    if (!m_failed) {
        loadState(options.legacySeedVersion);
    }
}

ReleaseNotesStore::~ReleaseNotesStore() = default;

const QLoggingCategory& ReleaseNotesStore::logCategory() const
{
    return m_category ? *m_category : lcReleaseNotes();
}

void ReleaseNotesStore::loadState(const QString& legacySeedVersion)
{
    if (!m_stateFilePath.isEmpty() && QFile::exists(m_stateFilePath)) {
        readStateObject(m_stateFilePath, logCategory(), &m_lastSeenVersion, &m_lastNotifiedVersion);
        return;
    }

    // First install or migration from a legacy store: seed from the legacy version
    // when valid, otherwise record the newest release silently so a fresh user sees
    // neither an unseen badge nor a startup update toast.
    QString seed;
    if (!legacySeedVersion.isEmpty() && isValidReleaseVersion(legacySeedVersion)) {
        seed = legacySeedVersion;
    } else {
        seed = latestVersion();
    }
    if (seed.isEmpty()) {
        return;
    }
    m_lastSeenVersion = seed;
    m_lastNotifiedVersion = seed;
    if (!m_stateFilePath.isEmpty()) {
        saveState();
    }
}

bool ReleaseNotesStore::saveState() const
{
    if (m_stateFilePath.isEmpty()) {
        return false;
    }

    const QFileInfo info(m_stateFilePath);
    const QString parentDir = info.absolutePath();
    QStringList missingDirs;
    QString current = parentDir;
    while (!current.isEmpty() && !QFileInfo::exists(current)) {
        missingDirs.append(current);
        const QString parent = QFileInfo(current).path();
        if (parent == current) {
            break;
        }
        current = parent;
    }
    if (!missingDirs.isEmpty()) {
        if (!QDir().mkpath(parentDir)) {
            qCWarning(logCategory()) << "could not create state directory" << parentDir;
            return false;
        }
        for (auto it = missingDirs.crbegin(); it != missingDirs.crend(); ++it) {
            if (!QFile::setPermissions(*it, kOwnerFolder)) {
                qCWarning(logCategory()) << "could not set owner-only permissions on state directory" << *it;
            }
        }
    }

    QJsonObject obj;
    if (!m_lastSeenVersion.isEmpty()) {
        obj.insert(QStringLiteral("lastSeenVersion"), m_lastSeenVersion);
    }
    if (!m_lastNotifiedVersion.isEmpty()) {
        obj.insert(QStringLiteral("lastNotifiedVersion"), m_lastNotifiedVersion);
    }
    QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    payload.append('\n');

    QSaveFile out(m_stateFilePath);
    if (!out.open(QIODevice::WriteOnly)) {
        qCWarning(logCategory()) << "could not write" << m_stateFilePath << ":" << out.errorString();
        return false;
    }
    if (!out.setPermissions(kOwnerOnly)) {
        qCWarning(logCategory()) << "could not set permissions on" << m_stateFilePath << ":" << out.errorString();
        out.cancelWriting();
        return false;
    }
    if (out.write(payload) != payload.size()) {
        qCWarning(logCategory()) << "short write to" << m_stateFilePath << ":" << out.errorString();
        out.cancelWriting();
        return false;
    }
    if (!out.commit()) {
        qCWarning(logCategory()) << "could not commit" << m_stateFilePath << ":" << out.errorString();
        return false;
    }
    return true;
}

bool ReleaseNotesStore::failed() const
{
    return m_failed;
}

QString ReleaseNotesStore::latestVersion() const
{
    return m_entries.isEmpty() ? QString() : m_entries.first().version;
}

QString ReleaseNotesStore::lastSeenVersion() const
{
    return m_lastSeenVersion;
}

QString ReleaseNotesStore::lastNotifiedVersion() const
{
    return m_lastNotifiedVersion;
}

bool ReleaseNotesStore::hasUnseen() const
{
    return isStrictlyNewer(latestVersion(), m_lastSeenVersion);
}

int ReleaseNotesStore::unseenCount() const
{
    const ParsedSemVer baseline = parseSemVer(m_lastSeenVersion);
    if (!baseline.valid) {
        return 0;
    }
    int count = 0;
    for (const ReleaseEntry& entry : m_entries) {
        const ParsedSemVer entryVer = parseSemVer(entry.version);
        if (entryVer.valid && compareParsedSemVer(entryVer, baseline) > 0) {
            ++count;
        }
    }
    return count;
}

const QList<ReleaseEntry>& ReleaseNotesStore::entries() const
{
    return m_entries;
}

QVariantList ReleaseNotesStore::releases() const
{
    return releaseNotesToVariantList(m_entries, m_lastSeenVersion, m_appName);
}

QVariantList ReleaseNotesStore::releasesSince(const QString& baselineSeenVersion) const
{
    return releaseNotesToVariantList(m_entries, baselineSeenVersion, m_appName);
}

QString ReleaseNotesStore::takeStartupToast()
{
    if (!hasUnseen()) {
        return {};
    }
    const QString latest = latestVersion();
    const ParsedSemVer latestVer = parseSemVer(latest);
    const ParsedSemVer notifiedVer = parseSemVer(m_lastNotifiedVersion);
    if (notifiedVer.valid && compareParsedSemVer(latestVer, notifiedVer) <= 0) {
        return {};
    }
    m_lastNotifiedVersion = latest;
    saveState();
    return latest;
}

void ReleaseNotesStore::markSeen()
{
    const QString latest = latestVersion();
    const ParsedSemVer latestVer = parseSemVer(latest);
    if (!latestVer.valid) {
        return;
    }
    const bool wasUnseen = hasUnseen();
    const ParsedSemVer seenVer = parseSemVer(m_lastSeenVersion);
    const ParsedSemVer notifiedVer = parseSemVer(m_lastNotifiedVersion);
    const bool advanceSeen = !seenVer.valid || compareParsedSemVer(latestVer, seenVer) > 0;
    const bool advanceNotified = !notifiedVer.valid || compareParsedSemVer(latestVer, notifiedVer) > 0;
    if (!advanceSeen && !advanceNotified) {
        return;
    }
    if (advanceSeen) {
        m_lastSeenVersion = latest;
    }
    if (advanceNotified) {
        m_lastNotifiedVersion = latest;
    }
    saveState();
    if (wasUnseen && !hasUnseen()) {
        Q_EMIT unseenChanged();
    }
}

void ReleaseNotesStore::reloadState()
{
    if (m_failed || m_stateFilePath.isEmpty() || !QFile::exists(m_stateFilePath)) {
        return;
    }
    const bool wasUnseen = hasUnseen();
    const int oldUnseenCount = unseenCount();
    QString diskSeen;
    QString diskNotified;
    if (!readStateObject(m_stateFilePath, logCategory(), &diskSeen, &diskNotified)) {
        return;
    }
    m_lastSeenVersion = diskSeen;
    m_lastNotifiedVersion = diskNotified;
    if (hasUnseen() != wasUnseen || unseenCount() != oldUnseenCount) {
        Q_EMIT unseenChanged();
    }
}

} // namespace PhosphorFsLoader
