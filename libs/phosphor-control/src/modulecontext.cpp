// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ModuleContext.h"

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

ModuleContext::ModuleContext(ModuleHost* host, const ModuleMetadata& metadata)
    : m_host(host)
    , m_metadata(metadata)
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
    if (!notice) {
        m_errors.append(QStringLiteral("registered a null notice"));
        return false;
    }
    if (m_notices.contains(QPointer<Notice>(notice))) {
        m_errors.append(QStringLiteral("registered a notice twice"));
        return false;
    }
    if (notice->thread() != QThread::currentThread()) {
        m_errors.append(QStringLiteral("registered a notice that lives in another thread"));
        return false;
    }
    m_notices.append(notice);
    return true;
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

PhosphorConfig::IBackend* ModuleContext::configBackend(const QString& path, const ConfigBackendFactory& create)
{
    if (!QDir::isAbsolutePath(path)) {
        m_errors.append(QStringLiteral("opened config file %1, which is not an absolute path").arg(path));
        return nullptr;
    }
    // QDir::isAbsolutePath also passes a Qt resource path, which no backend
    // can write, and a path that ends in a separator, `.` or `..`, which
    // names a directory.
    if (path.startsWith(QLatin1Char(':'))) {
        m_errors.append(QStringLiteral("opened config file %1, which is a Qt resource path").arg(path));
        return nullptr;
    }
    const QString fileName = QFileInfo(path).fileName();
    if (fileName.isEmpty() || fileName == QLatin1String(".") || fileName == QLatin1String("..")) {
        m_errors.append(QStringLiteral("opened config file %1, which has no file name").arg(path));
        return nullptr;
    }
    PhosphorConfig::IBackend* const backend = m_host->sharedConfigBackend(path, create);
    if (!backend) {
        m_errors.append(QStringLiteral("could not open config file %1").arg(path));
    }
    return backend;
}

} // namespace PhosphorControl
