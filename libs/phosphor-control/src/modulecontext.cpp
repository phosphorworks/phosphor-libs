// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ModuleContext.h"

#include "modulemetadatakeys_p.h"

#include "PhosphorControl/ApplicationController.h"
#include "PhosphorControl/ModuleHost.h"
#include "PhosphorControl/ISearchProvider.h"
#include "PhosphorControl/Notice.h"
#include "PhosphorControl/PageController.h"
#include "PhosphorControl/PageToggle.h"
#include "PhosphorControl/StagingDomain.h"

#include <PhosphorConfig/IBackend.h>

#include <QDir>
#include <QFileInfo>
#include <QThread>

#include <algorithm>

namespace PhosphorControl {

namespace {

bool recordPageAlias(const QString& alias, const QString& target, QList<QPair<QString, QString>>& out,
                     QSet<QString>& seen, QStringList& errors)
{
    if (alias.isEmpty() || ModuleMetadataKeys::hasControlCharacter(alias)) {
        errors.append(QStringLiteral("registered an empty or invalid page alias"));
        return false;
    }
    if (target.isEmpty() || ModuleMetadataKeys::hasControlCharacter(target)) {
        errors.append(QStringLiteral("registered page alias %1 with an empty or invalid target").arg(alias));
        return false;
    }
    if (seen.contains(alias)) {
        errors.append(QStringLiteral("registered page alias %1 twice").arg(alias));
        return false;
    }
    seen.insert(alias);
    out.append({alias, target});
    return true;
}

bool recordPageAliases(const QHash<QString, QString>& aliases, QList<QPair<QString, QString>>& out, QSet<QString>& seen,
                       QStringList& errors)
{
    QStringList keys = aliases.keys();
    std::sort(keys.begin(), keys.end());
    bool allOk = true;
    for (const QString& alias : std::as_const(keys)) {
        if (!recordPageAlias(alias, aliases.value(alias), out, seen, errors)) {
            allOk = false;
        }
    }
    return allOk;
}

bool recordShortcutEntry(const ShortcutReferenceEntry& entry, QList<ShortcutReferenceEntry>& out, QStringList& errors)
{
    if (entry.action.trimmed().isEmpty()) {
        errors.append(QStringLiteral("registered a shortcut reference entry with no action description"));
        return false;
    }
    out.append(entry);
    return true;
}

bool recordReleaseNotes(const ReleaseNotesSource& source, std::optional<ReleaseNotesSource>& out, QStringList& errors)
{
    if (out.has_value()) {
        errors.append(QStringLiteral("registered release notes twice"));
        return false;
    }
    if (!ModuleMetadataKeys::isValidReleaseNotesPath(source.releaseFilePath)) {
        errors.append(QStringLiteral("registered release notes with an invalid path %1").arg(source.releaseFilePath));
        return false;
    }
    if (!source.appDirectory.isEmpty() && !ModuleMetadataKeys::isValidAppDirectory(source.appDirectory)) {
        errors.append(
            QStringLiteral("registered release notes with an invalid app directory %1").arg(source.appDirectory));
        return false;
    }
    if (!source.appVersion.isEmpty() && !ModuleMetadataKeys::isValidSemVer(source.appVersion)) {
        errors.append(QStringLiteral("registered release notes with an invalid version %1").arg(source.appVersion));
        return false;
    }
    if (!source.stateFilePath.isEmpty() && !ModuleMetadataKeys::isValidReleaseNotesStatePath(source.stateFilePath)) {
        errors.append(
            QStringLiteral("registered release notes with an invalid state file path %1").arg(source.stateFilePath));
        return false;
    }
    if (!source.issuesUrl.isEmpty() && !ModuleMetadataKeys::isValidIssuesUrl(source.issuesUrl)) {
        errors.append(QStringLiteral("registered release notes with an invalid issues URL %1").arg(source.issuesUrl));
        return false;
    }
    if (!source.stateFilePath.isEmpty()) {
        if (!QDir::isAbsolutePath(source.stateFilePath) || source.stateFilePath.startsWith(QLatin1Char(':'))
            || ModuleMetadataKeys::hasControlCharacter(source.stateFilePath)) {
            errors.append(QStringLiteral("registered release notes with an invalid state file path %1")
                              .arg(source.stateFilePath));
            return false;
        }
    }
    out = source;
    return true;
}

bool recordNotice(Notice* notice, QList<QPointer<Notice>>& out, QStringList& errors)
{
    if (!notice) {
        errors.append(QStringLiteral("registered a null notice"));
        return false;
    }
    if (out.contains(QPointer<Notice>(notice))) {
        errors.append(QStringLiteral("registered a notice twice"));
        return false;
    }
    if (notice->thread() != QThread::currentThread()) {
        errors.append(QStringLiteral("registered a notice that lives in another thread"));
        return false;
    }
    out.append(notice);
    return true;
}

} // namespace

ModuleContext::ModuleContext(ModuleHost* host, const ModuleMetadata& metadata,
                             const QList<ConfigFileEntry>* pendingPrepareConfigFiles)
    : m_host(host)
    , m_metadata(metadata)
    , m_pendingPrepareConfigFiles(pendingPrepareConfigFiles)
{
}

QString ModuleContext::moduleId() const
{
    return m_metadata.id;
}

const ModuleMetadata& ModuleContext::metadata() const
{
    return m_metadata;
}

QString ModuleContext::pageId(const QString& localPageId) const
{
    return ModuleHost::pageId(m_metadata.id, localPageId);
}

ApplicationController* ModuleContext::application() const
{
    return m_host->m_controller.data();
}

QString ModuleContext::registeredAs(const StagingDomain* domain) const
{
    for (const PageRegistration& page : m_pages) {
        if (page.controller.data() == domain) {
            return QStringLiteral("page %1's controller").arg(page.localId);
        }
    }
    for (const ExtensionRegistration& extension : m_extensions) {
        if (extension.domain.data() == domain) {
            return QStringLiteral("extension %1's domain").arg(extension.localId);
        }
    }
    for (const QPointer<StagingDomain>& headless : m_domains) {
        if (headless.data() == domain) {
            return QStringLiteral("a headless domain");
        }
    }
    return QString();
}

bool ModuleContext::registerPage(const QString& localPageId, PageController* controller, const QUrl& qmlSource)
{
    if (!m_metadata.page(localPageId)) {
        m_errors.append(QStringLiteral("registered page %1, which the metadata does not declare").arg(localPageId));
        return false;
    }
    if (m_metadata.page(localPageId)->group) {
        // The host shows a group itself, with no QML and a placeholder that
        // is never dirty.
        m_errors.append(QStringLiteral("registered page %1, which is a group").arg(localPageId));
        return false;
    }
    if (m_registeredPages.contains(localPageId)) {
        m_errors.append(QStringLiteral("registered page %1 twice").arg(localPageId));
        return false;
    }
    if (!controller) {
        m_errors.append(QStringLiteral("registered page %1 with no controller").arg(localPageId));
        return false;
    }
    const QString scoped = pageId(localPageId);
    if (controller->id() != scoped) {
        m_errors.append(
            QStringLiteral("page %1's controller has id %2, expected %3").arg(localPageId, controller->id(), scoped));
        return false;
    }
    if (controller->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("page %1's controller lives in another thread").arg(localPageId));
        return false;
    }
    if (qmlSource.isEmpty() || !qmlSource.isValid()) {
        // A page with no QML would read as a category to the registry: no
        // row, no search result and an empty page body.
        m_errors.append(QStringLiteral("page %1 has no valid QML source").arg(localPageId));
        return false;
    }
    if (qmlSource.isRelative()) {
        // The page host would resolve it against its own location, not the
        // module's, and load nothing.
        m_errors.append(
            QStringLiteral("page %1's QML source %2 is not an absolute URL").arg(localPageId, qmlSource.toString()));
        return false;
    }
    if (const QString taken = registeredAs(controller); !taken.isEmpty()) {
        m_errors.append(QStringLiteral("page %1's controller is already registered as %2").arg(localPageId, taken));
        return false;
    }
    m_pages.append(PageRegistration{localPageId, controller, qmlSource});
    m_registeredPages.insert(localPageId);
    return true;
}

bool ModuleContext::registerDomain(StagingDomain* domain)
{
    if (!domain) {
        m_errors.append(QStringLiteral("registered a null domain"));
        return false;
    }
    if (const QString taken = registeredAs(domain); !taken.isEmpty()) {
        m_errors.append(QStringLiteral("registered a domain that is already registered as %1").arg(taken));
        return false;
    }
    if (domain->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("registered a domain that lives in another thread"));
        return false;
    }
    m_domains.append(domain);
    return true;
}

bool ModuleContext::attachDomainToPage(StagingDomain* domain, const QString& localPageId)
{
    // Only a headless domain of this registration: a page's controller counts
    // toward its own page already, an extension's domain toward the page it
    // extends, and any other domain is not this module's to give a page.
    const bool extension =
        std::any_of(m_extensions.cbegin(), m_extensions.cend(), [domain](const ExtensionRegistration& registration) {
            return registration.domain.data() == domain;
        });
    const bool headless = domain && !extension && m_domains.contains(QPointer<StagingDomain>(domain));
    if (!headless) {
        m_errors.append(QStringLiteral("attached a domain to page %1 that it did not register as a headless domain")
                            .arg(localPageId));
        return false;
    }
    const ModulePageMetadata* const page = m_metadata.page(localPageId);
    if (!page) {
        m_errors.append(
            QStringLiteral("attached a domain to page %1, which the metadata does not declare").arg(localPageId));
        return false;
    }
    if (page->group) {
        m_errors.append(QStringLiteral("attached a domain to page %1, which is a group").arg(localPageId));
        return false;
    }
    if (m_omittedPages.contains(localPageId)) {
        m_errors.append(QStringLiteral("attached a domain to page %1, which it omits").arg(localPageId));
        return false;
    }
    const bool twice = std::any_of(
        m_attachments.cbegin(), m_attachments.cend(), [domain, &localPageId](const DomainAttachment& attachment) {
            return attachment.domain.data() == domain && attachment.localPageId == localPageId;
        });
    if (twice) {
        m_errors.append(QStringLiteral("attached a domain to page %1 twice").arg(localPageId));
        return false;
    }
    m_attachments.append(DomainAttachment{domain, localPageId});
    return true;
}

bool ModuleContext::omitPage(const QString& localPageId)
{
    if (!m_metadata.page(localPageId)) {
        m_errors.append(QStringLiteral("omitted page %1, which the metadata does not declare").arg(localPageId));
        return false;
    }
    if (m_omittedPages.contains(localPageId)) {
        m_errors.append(QStringLiteral("omitted page %1 twice").arg(localPageId));
        return false;
    }
    // Its descendants, and what was registered or attached for any of them,
    // are the host's to check once registerInto returns, since the module
    // may omit a page after it registered one under it.
    m_omittedPages.append(localPageId);
    return true;
}

bool ModuleContext::isPrimaryModule() const
{
    return !m_metadata.id.isEmpty() && m_host->m_primaryModule == m_metadata.id;
}

QStringList ModuleContext::moduleIds() const
{
    return m_host->moduleIds();
}

bool ModuleContext::setPageToggle(const QString& localPageId, PageToggle* toggle)
{
    if (!m_metadata.page(localPageId)) {
        m_errors.append(
            QStringLiteral("set a page toggle on page %1, which the metadata does not declare").arg(localPageId));
        return false;
    }
    if (m_omittedPages.contains(localPageId)) {
        m_errors.append(QStringLiteral("set a page toggle on page %1, which it omits").arg(localPageId));
        return false;
    }
    if (!toggle) {
        m_errors.append(QStringLiteral("set a null page toggle on page %1").arg(localPageId));
        return false;
    }
    const bool twice =
        std::any_of(m_toggles.cbegin(), m_toggles.cend(), [&localPageId](const ToggleRegistration& registration) {
            return registration.localPageId == localPageId;
        });
    if (twice) {
        m_errors.append(QStringLiteral("set a page toggle on page %1 twice").arg(localPageId));
        return false;
    }
    if (toggle->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("set a page toggle on page %1 that lives in another thread").arg(localPageId));
        return false;
    }
    // An omitted ancestor, which the module may name after this call, is the
    // host's to check once registerInto returns.
    m_toggles.append(ToggleRegistration{localPageId, toggle});
    return true;
}

bool ModuleContext::registerNotice(Notice* notice)
{
    return recordNotice(notice, m_notices, m_errors);
}

bool ModuleContext::setUnsavedChangesMessage(Notice* message)
{
    if (!message) {
        m_errors.append(QStringLiteral("set a null unsaved changes message"));
        return false;
    }
    if (m_hasUnsavedChangesMessage) {
        m_errors.append(QStringLiteral("set an unsaved changes message twice"));
        return false;
    }
    if (message->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("set an unsaved changes message that lives in another thread"));
        return false;
    }
    m_unsavedChangesMessage = message;
    m_hasUnsavedChangesMessage = true;
    return true;
}

bool ModuleContext::setSidebarHeader(const QUrl& qmlSource, QObject* object)
{
    if (m_sidebarHeader) {
        m_errors.append(QStringLiteral("set a sidebar header twice"));
        return false;
    }
    if (qmlSource.isEmpty() || !qmlSource.isValid()) {
        m_errors.append(QStringLiteral("set a sidebar header with no valid QML source"));
        return false;
    }
    if (qmlSource.isRelative()) {
        // The sidebar would resolve it against org.phosphor.control's own
        // QML directory, not the module's.
        m_errors.append(QStringLiteral("set a sidebar header whose QML source %1 is not an absolute URL")
                            .arg(qmlSource.toString()));
        return false;
    }
    if (object && object->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("set a sidebar header whose object lives in another thread"));
        return false;
    }
    m_sidebarHeader = SidebarHeaderRegistration{qmlSource, object, object != nullptr};
    return true;
}

bool ModuleContext::recordHeaderControl(const QUrl& qmlSource, QObject* object, int order,
                                        QList<HeaderControlRegistration>& out, QStringList& errors)
{
    if (qmlSource.isEmpty() || !qmlSource.isValid()) {
        errors.append(QStringLiteral("registered a header control with no valid QML source"));
        return false;
    }
    if (qmlSource.isRelative()) {
        errors.append(QStringLiteral("registered a header control whose QML source %1 is not an absolute URL")
                          .arg(qmlSource.toString()));
        return false;
    }
    if (object && object->thread() != QThread::currentThread()) {
        errors.append(QStringLiteral("registered a header control whose object lives in another thread"));
        return false;
    }
    out.append(HeaderControlRegistration{qmlSource, object, object != nullptr, order});
    return true;
}

bool ModuleContext::recordShortcutProvider(IShortcutReferenceProvider* provider,
                                           QList<ShortcutProviderRegistration>& out, QStringList& errors)
{
    if (!provider) {
        errors.append(QStringLiteral("registered a null shortcut reference provider"));
        return false;
    }
    const bool duplicate = std::any_of(out.cbegin(), out.cend(), [provider](const ShortcutProviderRegistration& reg) {
        return reg.provider == provider;
    });
    if (duplicate) {
        errors.append(QStringLiteral("registered a shortcut reference provider twice"));
        return false;
    }
    QObject* const object = dynamic_cast<QObject*>(provider);
    if (object && object->thread() != QThread::currentThread()) {
        errors.append(QStringLiteral("registered a shortcut reference provider that lives in another thread"));
        return false;
    }
    out.append(ShortcutProviderRegistration{provider, object, object != nullptr});
    return true;
}

bool ModuleContext::recordShortcutTableProvider(IShortcutTableProvider* provider,
                                                ShortcutTableProviderNotifier* notifier, bool hasNotifier,
                                                QList<ShortcutTableProviderRegistration>& out, QStringList& errors)
{
    if (!provider) {
        errors.append(QStringLiteral("registered a null shortcut table provider"));
        return false;
    }
    const bool duplicate =
        std::any_of(out.cbegin(), out.cend(), [provider](const ShortcutTableProviderRegistration& reg) {
            return reg.provider == provider;
        });
    if (duplicate) {
        errors.append(QStringLiteral("registered a shortcut table provider twice"));
        return false;
    }
    QObject* const object = dynamic_cast<QObject*>(provider);
    if (object && object->thread() != QThread::currentThread()) {
        errors.append(QStringLiteral("registered a shortcut table provider that lives in another thread"));
        return false;
    }
    if (hasNotifier && !notifier) {
        errors.append(QStringLiteral("registered a shortcut table provider with a null notifier"));
        return false;
    }
    if (notifier && notifier->thread() != QThread::currentThread()) {
        errors.append(QStringLiteral("registered a shortcut table provider whose notifier lives in another thread"));
        return false;
    }
    out.append(ShortcutTableProviderRegistration{provider, object, object != nullptr,
                                                 QPointer<ShortcutTableProviderNotifier>(notifier), hasNotifier});
    return true;
}

bool ModuleContext::recordConfigFile(const ModuleMetadata& metadata, const ConfigFileEntry& entry,
                                     QList<ConfigFileEntry>& out, QStringList& errors)
{
    if (!QDir::isAbsolutePath(entry.filePath) || entry.filePath.startsWith(QLatin1Char(':'))
        || ModuleMetadataKeys::hasControlCharacter(entry.filePath)) {
        errors.append(QStringLiteral("registered config file %1 with an invalid path").arg(entry.filePath));
        return false;
    }
    const QString fileName = QFileInfo(entry.filePath).fileName();
    if (fileName.isEmpty() || fileName == QLatin1String(".") || fileName == QLatin1String("..")) {
        errors.append(QStringLiteral("registered config file %1 with no file name").arg(entry.filePath));
        return false;
    }
    if (!entry.ownerId.isEmpty() && entry.ownerId != metadata.id) {
        errors.append(QStringLiteral("registered config file %1 with ownerId %2 instead of %3")
                          .arg(entry.filePath, entry.ownerId, metadata.id));
        return false;
    }
    ConfigFileEntry normalized = entry;
    normalized.ownerId = metadata.id;
    if (normalized.ownerName.isEmpty()) {
        normalized.ownerName = metadata.name.isEmpty() ? normalized.ownerId : metadata.name;
    }
    normalized.hasError = normalized.hasError || !normalized.error.isEmpty();

    const bool duplicate = std::any_of(out.cbegin(), out.cend(), [&normalized](const ConfigFileEntry& existing) {
        return existing.ownerId == normalized.ownerId && existing.filePath == normalized.filePath;
    });
    if (duplicate) {
        errors.append(QStringLiteral("registered config file %1 twice").arg(normalized.filePath));
        return false;
    }
    out.append(std::move(normalized));
    return true;
}

bool ModuleContext::recordConfigFileErrorUpdate(const ModuleHost* host, const ModuleMetadata& metadata,
                                                const QString& filePath, const QString& error,
                                                QList<ConfigFileEntry>& entries,
                                                const QList<ConfigFileEntry>* pendingPrepareConfigFiles,
                                                QList<QPair<QString, QString>>& updates, QStringList& errors)
{
    for (ConfigFileEntry& entry : entries) {
        if (entry.filePath == filePath) {
            entry.error = error;
            entry.hasError = !error.isEmpty();
            return true;
        }
    }
    if (pendingPrepareConfigFiles) {
        const bool inPendingPrepare =
            std::any_of(pendingPrepareConfigFiles->cbegin(), pendingPrepareConfigFiles->cend(),
                        [&filePath](const ConfigFileEntry& entry) {
                            return entry.filePath == filePath;
                        });
        if (inPendingPrepare) {
            updates.append({filePath, error});
            return true;
        }
    }
    if (host && host->hasModuleConfigFile(metadata.id, filePath)) {
        updates.append({filePath, error});
        return true;
    }
    errors.append(QStringLiteral("updated error for unregistered config file %1").arg(filePath));
    return false;
}

bool ModuleContext::registerHeaderControl(const QUrl& qmlSource, QObject* object, int order)
{
    return recordHeaderControl(qmlSource, object, order, m_headerControls, m_errors);
}

bool ModuleContext::registerPageAlias(const QString& alias, const QString& target)
{
    return recordPageAlias(alias, target, m_pageAliases, m_registeredAliases, m_errors);
}

bool ModuleContext::registerPageAliases(const QHash<QString, QString>& aliases)
{
    return recordPageAliases(aliases, m_pageAliases, m_registeredAliases, m_errors);
}

bool ModuleContext::registerShortcutReference(const ShortcutReferenceEntry& entry)
{
    return recordShortcutEntry(entry, m_shortcutEntries, m_errors);
}

bool ModuleContext::registerShortcutReferenceProvider(IShortcutReferenceProvider* provider)
{
    return recordShortcutProvider(provider, m_shortcutProviders, m_errors);
}

bool ModuleContext::registerShortcutTableProvider(IShortcutTableProvider* provider)
{
    return recordShortcutTableProvider(provider, nullptr, false, m_shortcutTableProviders, m_errors);
}

bool ModuleContext::registerShortcutTableProvider(IShortcutTableProvider* provider,
                                                  ShortcutTableProviderNotifier* notifier)
{
    return recordShortcutTableProvider(provider, notifier, true, m_shortcutTableProviders, m_errors);
}

bool ModuleContext::registerConfigFile(const ConfigFileEntry& entry)
{
    return recordConfigFile(m_metadata, entry, m_configFiles, m_errors);
}

bool ModuleContext::updateConfigFileError(const QString& filePath, const QString& error)
{
    return recordConfigFileErrorUpdate(m_host, m_metadata, filePath, error, m_configFiles, m_pendingPrepareConfigFiles,
                                       m_configFileErrorUpdates, m_errors);
}

bool ModuleContext::registerReleaseNotes(const ReleaseNotesSource& source)
{
    return recordReleaseNotes(source, m_releaseNotes, m_errors);
}

bool ModuleContext::registerExtension(const QString& localExtensionId, StagingDomain* domain, const QUrl& qmlSource)
{
    if (!m_metadata.extension(localExtensionId)) {
        m_errors.append(
            QStringLiteral("registered extension %1, which the metadata does not declare").arg(localExtensionId));
        return false;
    }
    if (m_registeredExtensions.contains(localExtensionId)) {
        m_errors.append(QStringLiteral("registered extension %1 twice").arg(localExtensionId));
        return false;
    }
    if (!domain) {
        m_errors.append(QStringLiteral("registered extension %1 with no domain").arg(localExtensionId));
        return false;
    }
    if (const QString taken = registeredAs(domain); !taken.isEmpty()) {
        m_errors.append(
            QStringLiteral("extension %1's domain is already registered as %2").arg(localExtensionId, taken));
        return false;
    }
    if (domain->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("extension %1's domain lives in another thread").arg(localExtensionId));
        return false;
    }
    if (qmlSource.isEmpty() || !qmlSource.isValid()) {
        m_errors.append(QStringLiteral("extension %1 has no valid QML source").arg(localExtensionId));
        return false;
    }
    if (qmlSource.isRelative()) {
        // ExtensionFrame's Loader would resolve it against
        // org.phosphor.control's own QML directory, not the module's, and
        // load the wrong file or none.
        m_errors.append(QStringLiteral("extension %1's QML source %2 is not an absolute URL")
                            .arg(localExtensionId, qmlSource.toString()));
        return false;
    }
    // In m_domains only for the host's checks after registerInto. The host
    // registers and attaches it once the section is shown.
    m_domains.append(domain);
    m_extensions.append(ExtensionRegistration{localExtensionId, domain, qmlSource});
    m_registeredExtensions.insert(localExtensionId);
    return true;
}

bool ModuleContext::registerSearchProvider(ISearchProvider* provider)
{
    return addSearchProvider(provider, nullptr, false);
}

bool ModuleContext::registerSearchProvider(ISearchProvider* provider, SearchProviderNotifier* notifier)
{
    return addSearchProvider(provider, notifier, true);
}

bool ModuleContext::addSearchProvider(ISearchProvider* provider, SearchProviderNotifier* notifier, bool hasNotifier)
{
    if (!provider) {
        m_errors.append(QStringLiteral("registered a null search provider"));
        return false;
    }
    if (!m_metadata.searchProviders) {
        m_errors.append(
            QStringLiteral("registered a search provider without \"SearchProviders\": true in its metadata"));
        return false;
    }
    const bool registered = std::any_of(m_searchProviders.cbegin(), m_searchProviders.cend(),
                                        [provider](const SearchProviderRegistration& registration) {
                                            return registration.provider == provider;
                                        });
    if (registered) {
        m_errors.append(QStringLiteral("registered a search provider twice"));
        return false;
    }
    // ISearchProvider is not a QObject, but a provider that also is one gets
    // the checks a domain gets: its thread now, and whether it is still
    // there when the host checks the registration and each time it is
    // asked for its entries.
    QObject* const object = dynamic_cast<QObject*>(provider);
    if (object && object->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("registered a search provider that lives in another thread"));
        return false;
    }
    if (hasNotifier && !notifier) {
        m_errors.append(QStringLiteral("registered a search provider with a null notifier"));
        return false;
    }
    if (notifier && notifier->thread() != QThread::currentThread()) {
        // Its entriesChanged would reach the host on another thread.
        m_errors.append(QStringLiteral("registered a search provider whose notifier lives in another thread"));
        return false;
    }
    // The host asks it for its entries once the registration is kept, and
    // listens to the notifier from then on.
    m_searchProviders.append(
        SearchProviderRegistration{provider, object, object != nullptr, QPointer<QObject>(notifier), hasNotifier});
    return true;
}

PhosphorConfig::IBackend* ModuleContext::openConfigBackend(ModuleHost* host, const QString& path,
                                                           const ConfigBackendFactory& create, QStringList& errors)
{
    if (!QDir::isAbsolutePath(path)) {
        errors.append(QStringLiteral("opened config file %1, which is not an absolute path").arg(path));
        return nullptr;
    }
    // QDir::isAbsolutePath also passes a Qt resource path, which no backend
    // can write, and a path that ends in a separator, `.` or `..`, which
    // names a directory.
    if (path.startsWith(QLatin1Char(':'))) {
        errors.append(QStringLiteral("opened config file %1, which is a Qt resource path").arg(path));
        return nullptr;
    }
    const QString fileName = QFileInfo(path).fileName();
    if (fileName.isEmpty() || fileName == QLatin1String(".") || fileName == QLatin1String("..")) {
        errors.append(QStringLiteral("opened config file %1, which has no file name").arg(path));
        return nullptr;
    }
    PhosphorConfig::IBackend* const backend = host->sharedConfigBackend(path, create);
    if (!backend) {
        errors.append(QStringLiteral("could not open config file %1").arg(path));
    }
    return backend;
}

PhosphorConfig::IBackend* ModuleContext::configBackend(const QString& path, const ConfigBackendFactory& create)
{
    return openConfigBackend(m_host, path, create, m_errors);
}

ModulePrepareContext::ModulePrepareContext(ModuleHost* host, const ModuleMetadata& metadata)
    : m_host(host)
    , m_metadata(metadata)
{
}

QString ModulePrepareContext::moduleId() const
{
    return m_metadata.id;
}

const ModuleMetadata& ModulePrepareContext::metadata() const
{
    return m_metadata;
}

QString ModulePrepareContext::pageId(const QString& localPageId) const
{
    return ModuleHost::pageId(m_metadata.id, localPageId);
}

ApplicationController* ModulePrepareContext::application() const
{
    return m_host->m_controller.data();
}

bool ModulePrepareContext::isPrimaryModule() const
{
    return !m_metadata.id.isEmpty() && m_host->m_primaryModule == m_metadata.id;
}

bool ModulePrepareContext::registerHeaderControl(const QUrl& qmlSource, QObject* object, int order)
{
    return ModuleContext::recordHeaderControl(qmlSource, object, order, m_headerControls, m_errors);
}

bool ModulePrepareContext::registerPageAlias(const QString& alias, const QString& target)
{
    return recordPageAlias(alias, target, m_pageAliases, m_registeredAliases, m_errors);
}

bool ModulePrepareContext::registerPageAliases(const QHash<QString, QString>& aliases)
{
    return recordPageAliases(aliases, m_pageAliases, m_registeredAliases, m_errors);
}

bool ModulePrepareContext::registerShortcutReference(const ShortcutReferenceEntry& entry)
{
    return recordShortcutEntry(entry, m_shortcutEntries, m_errors);
}

bool ModulePrepareContext::registerShortcutReferenceProvider(IShortcutReferenceProvider* provider)
{
    return ModuleContext::recordShortcutProvider(provider, m_shortcutProviders, m_errors);
}

bool ModulePrepareContext::registerShortcutTableProvider(IShortcutTableProvider* provider)
{
    return ModuleContext::recordShortcutTableProvider(provider, nullptr, false, m_shortcutTableProviders, m_errors);
}

bool ModulePrepareContext::registerShortcutTableProvider(IShortcutTableProvider* provider,
                                                         ShortcutTableProviderNotifier* notifier)
{
    return ModuleContext::recordShortcutTableProvider(provider, notifier, true, m_shortcutTableProviders, m_errors);
}

bool ModulePrepareContext::registerConfigFile(const ConfigFileEntry& entry)
{
    return ModuleContext::recordConfigFile(m_metadata, entry, m_configFiles, m_errors);
}

bool ModulePrepareContext::updateConfigFileError(const QString& filePath, const QString& error)
{
    return ModuleContext::recordConfigFileErrorUpdate(m_host, m_metadata, filePath, error, m_configFiles, nullptr,
                                                      m_configFileErrorUpdates, m_errors);
}

bool ModulePrepareContext::registerReleaseNotes(const ReleaseNotesSource& source)
{
    return recordReleaseNotes(source, m_releaseNotes, m_errors);
}

bool ModulePrepareContext::registerNotice(Notice* notice)
{
    return recordNotice(notice, m_notices, m_errors);
}

PhosphorConfig::IBackend* ModulePrepareContext::configBackend(const QString& path, const ConfigBackendFactory& create)
{
    return ModuleContext::openConfigBackend(m_host, path, create, m_errors);
}

void ModulePrepareContext::reportError(const QString& reason)
{
    m_errors.append(reason.trimmed().isEmpty() ? QStringLiteral("module preparation failed") : reason.trimmed());
}

} // namespace PhosphorControl
