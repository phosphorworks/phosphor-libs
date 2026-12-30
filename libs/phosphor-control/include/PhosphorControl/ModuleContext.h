// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "PhosphorControl/ConfigFileEntry.h"
#include "PhosphorControl/ModuleMetadata.h"
#include "PhosphorControl/ModuleReleaseNotes.h"
#include "PhosphorControl/ShortcutReference.h"
#include "PhosphorControl/ShortcutTable.h"
#include "phosphorcontrol_export.h"

#include <QHash>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QtCore/qtclasshelpermacros.h>

#include <functional>
#include <memory>
#include <optional>

namespace PhosphorConfig {
class IBackend;
}

namespace PhosphorControl {

class ApplicationController;
class ModuleHost;
class ISearchProvider;
class Notice;
class PageController;
class PageToggle;
class SearchProviderNotifier;
class StagingDomain;

/// What the host hands a module while it loads (IControlModule::registerInto).
///
/// Page ids are scoped: a module declares `snapping/behavior` in its metadata,
/// and the host knows the page as `placement:snapping/behavior`, so two modules
/// can never collide. A module builds each PageController with
/// pageId(localId) and registers it under its local id.
///
/// The context only records. Once registerInto returns, the host checks the
/// whole registration and binds it all, or, when anything was refused or a
/// declared page or extension is missing, keeps none of it: no page is bound,
/// no domain joins Apply and no search provider is asked for its entries.
/// Ownership follows the same split. On success a controller or domain with
/// no QObject parent is adopted by the ApplicationController. On failure
/// nothing is adopted, so parent what you create to the module's root
/// object.
///
/// configBackend() is the one call that acts at once: the backend is shared
/// with the other modules writing that file, so it exists whether or not this
/// registration is kept.
///
/// The context exists only for the duration of registerInto. Do not keep a
/// reference to it.
class PHOSPHORCONTROL_EXPORT ModuleContext
{
public:
    Q_DISABLE_COPY_MOVE(ModuleContext)

    [[nodiscard]] QString moduleId() const;
    [[nodiscard]] const ModuleMetadata& metadata() const;

    /// The scoped id of the module's page @p localPageId.
    [[nodiscard]] QString pageId(const QString& localPageId) const;

    /// The application the module loads into, for reads (the page registry,
    /// the mode, the current page), navigation, its signals and short
    /// messages (ApplicationController::notify). Null once the
    /// application is gone. Do not register pages or domains through it
    /// (ApplicationController::registerPage, registerDomain, bindPage,
    /// attachDomainToPage): that skips every check this context makes, and
    /// what it registers is kept even when the host refuses the module. It
    /// is not allowed, and a module that does it breaks the contract.
    [[nodiscard]] ApplicationController* application() const;

    /// Register the controller and QML page for the metadata page
    /// @p localPageId. Every page the metadata declares must be registered,
    /// except a group (ModulePageMetadata::group), which the host shows
    /// itself, and a page the module omits (omitPage). Refused, and recorded
    /// as a module error, for a page the metadata does not declare, a group,
    /// a page already registered, a null
    /// controller, a controller whose id() is not pageId(localPageId), a
    /// controller that lives in another thread, a @p qmlSource that is
    /// empty, invalid or relative (use the module's `qrc:` URL), or a
    /// controller already registered (for another page, as a headless
    /// domain or as an extension's domain).
    bool registerPage(const QString& localPageId, PageController* controller, const QUrl& qmlSource);

    /// Register a staging domain that has no page of its own, so it joins
    /// Apply, Discard and the dirty flag. Refused, and recorded as a module
    /// error, for a null domain, one already registered (as a headless domain,
    /// one of the module's page controllers, which join through registerPage,
    /// or an extension's domain), or one that lives in another thread.
    bool registerDomain(StagingDomain* domain);

    /// Count the headless domain @p domain as part of the page @p localPageId
    /// too: while the domain is dirty, so is the page, and a reset of the page
    /// resets the domain. For a domain that holds settings shown on more than
    /// one page, attached to each of them. The host attaches it once the
    /// registration is kept and the pages are bound
    /// (ApplicationController::attachDomainToPage). Refused, and recorded as
    /// a module error, unless @p domain was registered through this context
    /// with registerDomain() and the page is one the metadata declares that
    /// is not a group and is not omitted (omitPage). A domain attached to one
    /// page twice is refused too. The host also refuses the whole
    /// registration when a page that gets a domain is omitted later.
    bool attachDomainToPage(StagingDomain* domain, const QString& localPageId);

    /// Say that the page @p localPageId, with its local descendants, does
    /// not exist in this host, for example for a feature the host lacks. The
    /// module registers none of them, and the host keeps none of them on
    /// screen once the registration is kept: they leave the sidebar and
    /// search (PageRegistry::setPageHidden), keyboard next and previous skip
    /// them, and an extension that targets one of them is refused as for a
    /// page that does not exist. Until the module loads they show as its
    /// other pages do, since only its code can tell. When the page that the
    /// user opens loads its module and the module omits it, or the page is on
    /// screen already when its module omits it, the mode gate of
    /// ApplicationController moves away from it at once. Refused, and
    /// recorded as a module error, for a page the metadata does not declare
    /// or one omitted twice. The host refuses the whole registration when
    /// the module also registers an omitted page or attaches a domain to
    /// one.
    bool omitPage(const QString& localPageId);

    /// Register a dynamic search source, for content the metadata cannot
    /// list (rules, layouts, shaders). Once the registration is kept, the
    /// host asks it for its entries each time its SearchController
    /// (ModuleHost::setSearchController) rebuilds the index, and the first
    /// time right away, while a crash still counts against this module's
    /// load. That goes on as long as the ModuleHost lives, so the provider
    /// must live as long. A module is never unloaded, so a provider its root
    /// object owns does. Make it once per root object, not in each
    /// registerInto: a second ModuleHost in the process that loads the same
    /// file gets the same root object, and its registerInto must not free the
    /// provider the first host still asks. A provider that is also a QObject
    /// and is deleted anyway is no longer asked.
    ///
    /// Each entry is on one of this module's pages or a page one of its
    /// extensions targets, or is an action, which has no page. The host
    /// leaves out, with a warning, an entry on any other page. It also
    /// leaves out, quietly, one on a page whose module failed or was turned
    /// off after a crash, which shows that module's placeholder.
    ///
    /// Refused, and recorded as a module error, for a null provider, one
    /// registered twice, one that is a QObject living in another thread, or
    /// a module whose metadata does not say `"SearchProviders": true`, which
    /// is what makes the host load it for a search.
    bool registerSearchProvider(ISearchProvider* provider);
    /// registerSearchProvider(), with @p notifier to say when the provider's
    /// entries change. Each time the notifier emits
    /// SearchProviderNotifier::entriesChanged, once the registration is kept,
    /// the host has its search controller rebuild the index, so a search
    /// that stands shows the new entries. The notifier must live as long as
    /// the provider. Refused, and recorded as a module error, for the reasons
    /// above, a null notifier, and one that lives in another thread.
    bool registerSearchProvider(ISearchProvider* provider, SearchProviderNotifier* notifier);

    /// Whether the host made this module its primary module
    /// (ModuleHost::setPrimaryModule). Only the primary module's sidebar
    /// header is shown (setSidebarHeader).
    [[nodiscard]] bool isPrimaryModule() const;

    /// The ids of the modules that the host knows now, sorted, with this one
    /// (ModuleHost::moduleIds). A module that has no code loaded yet, that is
    /// disabled or that failed is in the list too. A page uses it to leave
    /// out a setting that another module shows. A module that the user
    /// installs later is not in it.
    [[nodiscard]] QStringList moduleIds() const;

    /// Give the sidebar row of the page @p localPageId a switch, for example
    /// the enable switch of the feature that the page and its children set
    /// up. A group page can have one too. The module owns @p toggle, sets
    /// its state, and stages the change that its checkedRequested() asks for
    /// (see PageToggle). The host gives it to the page once the registration
    /// is kept and the pages are bound (ApplicationController::setPageToggle).
    /// Refused, and recorded as a module error, for a page the metadata does
    /// not declare, a page that it omits (omitPage), a page that has one
    /// already, a null toggle and one that lives in another thread. The host
    /// refuses the whole registration when a page that gets a toggle is
    /// omitted later, or is a descendant of an omitted page.
    bool setPageToggle(const QString& localPageId, PageToggle* toggle);

    /// Show @p notice in the host window while its text is not empty, for a
    /// state of the module such as "the config file cannot be read". The
    /// module owns it, and sets and clears its text. The host adds it once
    /// the registration is kept (ApplicationController::addNotice). Refused,
    /// and recorded as a module error, for a null notice, one registered
    /// twice and one that lives in another thread.
    bool registerNotice(Notice* notice);

    /// Use the text of @p message in the unsaved changes footer while it is
    /// not empty, for example to say what Save does beyond saving. The module
    /// owns it, and sets and clears its text. The host adds it once the
    /// registration is kept (ApplicationController::addUnsavedChangesMessage).
    /// One for each module. Refused, and recorded as a module error, for a
    /// null message, a second one and one that lives in another thread.
    bool setUnsavedChangesMessage(Notice* message);

    /// Show the QML component at @p qmlSource at the top of the sidebar, for
    /// example a profile switcher, with @p object as its `headerObject`
    /// property (see ApplicationController::setSidebarHeader for what the
    /// component gets). The module owns @p object, which may be null. The
    /// host shows the header of its primary module only (isPrimaryModule),
    /// once the registration is kept, and records the header of any other
    /// module without showing it (ModuleHost::sidebarHeader). One for each
    /// module. Refused, and recorded as a module error, for a second one, a
    /// @p qmlSource that is empty, invalid or relative (use the module's
    /// `qrc:` URL), and an object that lives in another thread.
    bool setSidebarHeader(const QUrl& qmlSource, QObject* object);

    /// Add a QML control to the trailing area of the host window's header bar
    /// (SettingsAppWindow), with @p object as its `headerObject` property when
    /// non-null. Multiple modules may each contribute header controls. They
    /// sort by @p order ascending, then module id, then registration order.
    /// Refused, and recorded as a module error, for an empty, invalid or
    /// relative @p qmlSource, or an @p object that lives in another thread.
    bool registerHeaderControl(const QUrl& qmlSource, QObject* object = nullptr, int order = 0);

    /// Register a legacy page or `page#anchor` address alias that maps
    /// @p alias to @p target (for example `"old-page"` -> `"my-mod:page"` or
    /// `"general#gpu"` -> `"placement:general#my-mod:gpu"`). Refused, and
    /// recorded as a module error, for an empty @p alias or @p target, a
    /// string with control characters, or a duplicate @p alias within this
    /// registration.
    bool registerPageAlias(const QString& alias, const QString& target);

    /// Convenience overload registering every (alias, target) pair in @p aliases.
    /// Returns true when every entry is accepted.
    bool registerPageAliases(const QHash<QString, QString>& aliases);

    /// Contribute a static entry to the host's keyboard shortcut reference
    /// overlay. Refused, and recorded as a module error, when `entry.action`
    /// is empty.
    bool registerShortcutReference(const ShortcutReferenceEntry& entry);

    /// Contribute a dynamic provider of keyboard shortcut reference entries.
    /// The host asks it whenever the host refreshes the overlay
    /// (ModuleHost::refreshShortcutReferences). Refused, and recorded as a
    /// module error, for a null provider, one registered twice, or one that is
    /// a QObject living in another thread.
    bool registerShortcutReferenceProvider(IShortcutReferenceProvider* provider);

    /// Contribute a dynamic provider of editable keyboard shortcut table rows
    /// to ModuleHost::shortcutTable(). Refused, and recorded as a module error,
    /// for a null provider, one registered twice, or one that is a QObject
    /// living in another thread.
    bool registerShortcutTableProvider(IShortcutTableProvider* provider);
    /// registerShortcutTableProvider(), with @p notifier to announce staged or
    /// reloaded shortcut changes. Refused, and recorded as a module error, for
    /// the reasons above, a null notifier, or a notifier living in another
    /// thread.
    bool registerShortcutTableProvider(IShortcutTableProvider* provider, ShortcutTableProviderNotifier* notifier);

    /// Register a configuration file owned by this module so the settings
    /// shell can display its path and any read or parse error
    /// (ModuleHost::configFiles). Empty `ownerId` and `ownerName` default to
    /// this module's id and display name. Refused, and recorded as a module
    /// error, for a non-empty `ownerId` that does not match this module's id,
    /// a non-absolute, resource, or directory `filePath`, a path with control
    /// characters, or a duplicate `filePath` in this registration.
    bool registerConfigFile(const ConfigFileEntry& entry);

    /// Update the error message for a configuration file registered by this
    /// module during this registration or an earlier prepare phase. Passing an
    /// empty @p error clears `hasError`. Refused, and recorded as a module
    /// error, when @p filePath is not registered for this module.
    bool updateConfigFileError(const QString& filePath, const QString& error);

    /// Contribute a release notes source for ModuleReleaseNotes aggregation.
    /// One per module. Refused, and recorded as a module error, for a second
    /// source, an invalid or empty `releaseFilePath`, or an invalid
    /// `appDirectory`, `appVersion`, `issuesUrl` or `stateFilePath`.
    bool registerReleaseNotes(const ReleaseNotesSource& source);

    /// Register the section for the extension @p localExtensionId the
    /// metadata declares: its staging domain and the QML the page's ExtensionSlot
    /// shows. Once the section is shown (its target page offers the slot, and
    /// the page's own module has loaded), the domain joins Apply, Discard and
    /// the dirty flag and counts toward that page, for good. Until then it
    /// stays out of all of them, since nothing shows it. The QML gets the
    /// domain as its `domain` property, which it must declare (QtObject,
    /// required or not), and the ApplicationController as `settingsApp` if it
    /// declares that. Every declared extension must be
    /// registered, whether or not its target is installed. Refused, and
    /// recorded as a module error, for an extension the metadata does not
    /// declare, one registered twice, a null domain, a domain already
    /// registered (as a page controller, a headless domain or another
    /// extension's), one that lives in another thread, or a @p qmlSource that
    /// is empty, invalid or relative.
    bool registerExtension(const QString& localExtensionId, StagingDomain* domain, const QUrl& qmlSource);

    /// Makes the backend of a config file. @p path is the file to open, which
    /// is the file the module named but not always the string it passed:
    /// symbolic links are followed and `.` and `..` are resolved, so every
    /// spelling of one file arrives here as the same path. A host that
    /// redirects config files (ModuleHost::setConfigRedirect, as ModuleTestHost
    /// does) passes that path moved under its redirect directory.
    using ConfigBackendFactory = std::function<std::unique_ptr<PhosphorConfig::IBackend>(const QString& path)>;
    /// The config backend for the file at @p path, an absolute path, shared
    /// by every module that opens the same file, so one Apply writes each
    /// module's keys into one in-memory document and no module overwrites
    /// another's. Two paths name the same file when they lead to it through
    /// symbolic links, `.` or `..`, whether or not the file or its directory
    /// exists yet. The first module to open a file creates its backend with
    /// @p create; later ones get that backend and @p create is not called, so
    /// modules sharing a file must set its backend up alike. Each module
    /// wraps the backend in its own PhosphorConfig::Store or settings object.
    ///
    /// Sharing asks this of the modules:
    /// - Every Store on the backend must be given the same path resolver
    ///   object (PhosphorConfig::Schema::pathResolver is compared by pointer,
    ///   so an equal copy counts as another) and the same version stamp, key
    ///   and version. The first Store's settings stand, and what a later
    ///   Store brings instead is ignored, with a warning. A Store's migrations
    ///   run on the whole document, and write it to the file when they raise
    ///   its version.
    /// - A PhosphorConfig::JsonBackend allows one live group (IGroup) at a
    ///   time, whichever module holds it. A second one asserts in a debug
    ///   build and is read-only in a release build, so its writes are lost.
    ///   Open a group, use it and let it go without running other modules'
    ///   code in between.
    /// - sync(), commit() and reparseConfiguration() act on the whole
    ///   document. A write also saves what the other modules have not saved
    ///   yet, and a reparse drops it.
    ///
    /// The backend lives as long as the ApplicationController, which owns it,
    /// so a domain can still be applied through it after the ModuleHost is
    /// gone. It does not outlive the module's own objects, though. The
    /// controller destroys the backends first and the page controllers and
    /// domains it adopted from modules after them, and an object parented to
    /// the module's root lives until the process ends. So do not use the
    /// backend from a destructor, and do not keep one of its groups (IGroup)
    /// in a member: a PhosphorConfig::JsonBackend group reaches into its
    /// backend when it is destroyed.
    ///
    /// Returns null, and records a module error, when @p path is not
    /// absolute or @p create returns null. The same goes for a @p path that
    /// starts with `:` (a Qt resource, which cannot be written) or that names
    /// no file because it ends in a separator, `.` or `..`.
    PhosphorConfig::IBackend* configBackend(const QString& path, const ConfigBackendFactory& create);

private:
    friend class ModuleHost;
    friend class ModulePrepareContext;
    ModuleContext(ModuleHost* host, const ModuleMetadata& metadata,
                  const QList<ConfigFileEntry>* pendingPrepareConfigFiles = nullptr);

    struct PageRegistration
    {
        QString localId;
        QPointer<PageController> controller;
        QUrl qmlSource;
    };

    struct ExtensionRegistration
    {
        QString localId;
        QPointer<StagingDomain> domain;
        QUrl qmlSource;
    };

    struct SearchProviderRegistration
    {
        ISearchProvider* provider = nullptr;
        /// The provider as a QObject, when it is one, so its deletion shows.
        QPointer<QObject> object;
        bool isObject = false;
        /// The notifier registered with it (a SearchProviderNotifier), or
        /// null, and whether one was registered, so its deletion shows.
        QPointer<QObject> notifier;
        bool hasNotifier = false;
    };

    struct DomainAttachment
    {
        QPointer<StagingDomain> domain;
        QString localPageId;
    };

    struct ToggleRegistration
    {
        QString localPageId;
        QPointer<PageToggle> toggle;
    };

    /// What setSidebarHeader() recorded. hasObject tells an object that was
    /// deleted from none.
    struct SidebarHeaderRegistration
    {
        QUrl qmlSource;
        QPointer<QObject> object;
        bool hasObject = false;
    };

    struct HeaderControlRegistration
    {
        QUrl qmlSource;
        QPointer<QObject> object;
        bool hasObject = false;
        int order = 0;
    };

    struct ShortcutProviderRegistration
    {
        IShortcutReferenceProvider* provider = nullptr;
        QPointer<QObject> object;
        bool isObject = false;
    };

    struct ShortcutTableProviderRegistration
    {
        IShortcutTableProvider* provider = nullptr;
        QPointer<QObject> object;
        bool isObject = false;
        QPointer<ShortcutTableProviderNotifier> notifier;
        bool hasNotifier = false;
    };

    static bool recordHeaderControl(const QUrl& qmlSource, QObject* object, int order,
                                    QList<HeaderControlRegistration>& out, QStringList& errors);
    static bool recordShortcutProvider(IShortcutReferenceProvider* provider, QList<ShortcutProviderRegistration>& out,
                                       QStringList& errors);
    static bool recordShortcutTableProvider(IShortcutTableProvider* provider, ShortcutTableProviderNotifier* notifier,
                                            bool hasNotifier, QList<ShortcutTableProviderRegistration>& out,
                                            QStringList& errors);
    static bool recordConfigFile(const ModuleMetadata& metadata, const ConfigFileEntry& entry,
                                 QList<ConfigFileEntry>& out, QStringList& errors);
    static bool recordConfigFileErrorUpdate(const ModuleHost* host, const ModuleMetadata& metadata,
                                            const QString& filePath, const QString& error,
                                            QList<ConfigFileEntry>& entries,
                                            const QList<ConfigFileEntry>* pendingPrepareConfigFiles,
                                            QList<QPair<QString, QString>>& updates, QStringList& errors);
    static PhosphorConfig::IBackend* openConfigBackend(ModuleHost* host, const QString& path,
                                                       const ConfigBackendFactory& create, QStringList& errors);

    bool addSearchProvider(ISearchProvider* provider, SearchProviderNotifier* notifier, bool hasNotifier);

    /// How @p domain is already registered, for the refusal message, or empty
    /// when it is not.
    [[nodiscard]] QString registeredAs(const StagingDomain* domain) const;

    ModuleHost* m_host;
    const ModuleMetadata& m_metadata;
    const QList<ConfigFileEntry>* m_pendingPrepareConfigFiles = nullptr;
    QList<PageRegistration> m_pages;
    QList<ExtensionRegistration> m_extensions;
    QSet<QString> m_registeredPages;
    QSet<QString> m_registeredExtensions;
    QList<SearchProviderRegistration> m_searchProviders;
    QList<QPointer<StagingDomain>> m_domains;
    QList<DomainAttachment> m_attachments;
    /// The pages omitPage() named, by local id, in the order it named them.
    QStringList m_omittedPages;
    /// setPageToggle(), in the order of the calls.
    QList<ToggleRegistration> m_toggles;
    QList<QPointer<Notice>> m_notices;
    QPointer<Notice> m_unsavedChangesMessage;
    bool m_hasUnsavedChangesMessage = false;
    std::optional<SidebarHeaderRegistration> m_sidebarHeader;
    QList<HeaderControlRegistration> m_headerControls;
    QList<QPair<QString, QString>> m_pageAliases;
    QSet<QString> m_registeredAliases;
    QList<ShortcutReferenceEntry> m_shortcutEntries;
    QList<ShortcutProviderRegistration> m_shortcutProviders;
    std::optional<ReleaseNotesSource> m_releaseNotes;
    QStringList m_errors;
    QList<ShortcutTableProviderRegistration> m_shortcutTableProviders;
    QList<ConfigFileEntry> m_configFiles;
    QList<QPair<QString, QString>> m_configFileErrorUpdates;
};

/// What the host hands a module during the pre-load prepare phase
/// (IControlModulePrepare::prepare).
///
/// Prepare runs across all preparing modules in deterministic order
/// (`PrepareOrder`, then module id) before any module's registerInto() runs.
/// Use it for process-wide setup that sibling modules depend on (such as
/// configuration migration or registering a host adapter) and for host-level
/// contributions that must be active before the first page opens (header
/// controls, legacy page aliases, shortcut references, release notes, notices).
///
/// Like ModuleContext, registrations only record until prepare() returns. If
/// anything is refused or reportError() is called, nothing is kept and the
/// module enters ModuleHost::ModuleState::Failed. configBackend() acts at once.
///
/// The context exists only for the duration of prepare(). Do not keep a
/// reference to it.
class PHOSPHORCONTROL_EXPORT ModulePrepareContext
{
public:
    Q_DISABLE_COPY_MOVE(ModulePrepareContext)

    using ConfigBackendFactory = ModuleContext::ConfigBackendFactory;

    [[nodiscard]] QString moduleId() const;
    [[nodiscard]] const ModuleMetadata& metadata() const;
    [[nodiscard]] QString pageId(const QString& localPageId) const;
    [[nodiscard]] ApplicationController* application() const;
    [[nodiscard]] bool isPrimaryModule() const;

    bool registerHeaderControl(const QUrl& qmlSource, QObject* object = nullptr, int order = 0);
    bool registerPageAlias(const QString& alias, const QString& target);
    bool registerPageAliases(const QHash<QString, QString>& aliases);
    bool registerShortcutReference(const ShortcutReferenceEntry& entry);
    bool registerShortcutReferenceProvider(IShortcutReferenceProvider* provider);
    bool registerShortcutTableProvider(IShortcutTableProvider* provider);
    bool registerShortcutTableProvider(IShortcutTableProvider* provider, ShortcutTableProviderNotifier* notifier);
    bool registerConfigFile(const ConfigFileEntry& entry);
    bool updateConfigFileError(const QString& filePath, const QString& error);
    bool registerReleaseNotes(const ReleaseNotesSource& source);
    bool registerNotice(Notice* notice);
    PhosphorConfig::IBackend* configBackend(const QString& path, const ConfigBackendFactory& create);

    /// Record an unrecoverable preparation failure. The host keeps nothing
    /// registered into this context and marks the module Failed with @p reason.
    void reportError(const QString& reason);

private:
    friend class ModuleHost;
    ModulePrepareContext(ModuleHost* host, const ModuleMetadata& metadata);

    ModuleHost* m_host;
    const ModuleMetadata& m_metadata;
    QList<ModuleContext::HeaderControlRegistration> m_headerControls;
    QList<QPair<QString, QString>> m_pageAliases;
    QSet<QString> m_registeredAliases;
    QList<ShortcutReferenceEntry> m_shortcutEntries;
    QList<ModuleContext::ShortcutProviderRegistration> m_shortcutProviders;
    std::optional<ReleaseNotesSource> m_releaseNotes;
    QList<QPointer<Notice>> m_notices;
    QStringList m_errors;
    QList<ModuleContext::ShortcutTableProviderRegistration> m_shortcutTableProviders;
    QList<ConfigFileEntry> m_configFiles;
    QList<QPair<QString, QString>> m_configFileErrorUpdates;
};

} // namespace PhosphorControl
