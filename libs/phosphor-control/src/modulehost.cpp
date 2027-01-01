// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ModuleHost.h"

#include "moduleconfigbackends_p.h"
#include "moduleextensionentry_p.h"
#include "modulemetadatakeys_p.h"
#include "moduleloadrecord_p.h"

#include "PhosphorControl/ApplicationController.h"
#include "PhosphorControl/ModuleContext.h"
#include "PhosphorControl/ControlModule.h"
#include "PhosphorControl/ISearchProvider.h"
#include "PhosphorControl/ModulePlaceholderPage.h"
#include "PhosphorControl/PageController.h"
#include "PhosphorControl/PageRegistry.h"
#include "PhosphorControl/SearchController.h"
#include "PhosphorControl/SearchEntry.h"
#include "PhosphorControl/StagingDomain.h"

#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QPluginLoader>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QThread>
#include <QVariantMap>

#include <algorithm>
#include <memory>
#include <utility>

namespace PhosphorControl {

// Declared in moduleloadrecord_p.h, which logs under it too.
Q_LOGGING_CATEGORY(lcModuleHost, "phosphorcontrol.modulehost")

namespace {
const QString CategoryPrefix = QStringLiteral("@category/");
const QString RefusedPrefix = QStringLiteral("@refused/");
const QString DefaultCategory = QStringLiteral("apps");

bool isValidRefusedModuleId(QStringView s)
{
    if (s.isEmpty()) {
        return false;
    }
    const auto isAsciiAlnum = [](char16_t u) {
        return (u >= u'0' && u <= u'9') || (u >= u'A' && u <= u'Z') || (u >= u'a' && u <= u'z');
    };
    if (!isAsciiAlnum(s.at(0).unicode())) {
        return false;
    }
    for (qsizetype i = 1; i < s.size(); ++i) {
        const char16_t u = s.at(i).unicode();
        if (!isAsciiAlnum(u) && u != u'.' && u != u'_' && u != u'-') {
            return false;
        }
    }
    return true;
}

QString localizedStringFromJson(const QJsonObject& json, QLatin1String key, const QLocale& locale)
{
    QStringList variants;
    for (QString lang : locale.uiLanguages()) {
        lang.replace(QLatin1Char('-'), QLatin1Char('_'));
        if (!lang.isEmpty() && !variants.contains(lang)) {
            variants.append(lang);
        }
    }
    if (variants.isEmpty()) {
        variants.append(locale.name());
    }
    for (const QString& variant : std::as_const(variants)) {
        const QString localizedKey = QString(key) + QLatin1Char('[') + variant + QLatin1Char(']');
        const auto it = json.constFind(localizedKey);
        if (it != json.constEnd() && it->isString() && !it->toString().isEmpty()) {
            return it->toString();
        }
    }
    const auto base = json.constFind(key);
    return base != json.constEnd() && base->isString() ? base->toString() : QString();
}

// The reason for a module one of whose placeholders could not be
// registered. Placeholders are placed once, so loading it cannot work until
// the app restarts.
const QString PageNotPlaced = QStringLiteral("a page of it could not take its place in the sidebar");

// The reason for a module the catalog stopped offering (withdrawModule).
const QString FileRemoved = QStringLiteral("its file was removed or is no longer accepted");

// The reason for a module whose file now carries other metadata than its
// placeholders were built from.
const QString MetadataChanged =
    QStringLiteral("its metadata changed on disk after the app started, so it can be used only after a restart");

// The categories every host has. Their names are marked for extraction here
// and translated when start() builds the sidebar, through whatever
// translators the application has installed by then.
struct BaseCategory
{
    const char* id;
    const char* name;
    const char* icon;
    int order;
};
constexpr BaseCategory BaseCategories[] = {
    {"window-management", QT_TRANSLATE_NOOP("PhosphorControl::ModuleHost", "Window management"),
     "preferences-system-windows", 10},
    {"appearance", QT_TRANSLATE_NOOP("PhosphorControl::ModuleHost", "Appearance"), "preferences-desktop-theme-global",
     20},
    {"desktop", QT_TRANSLATE_NOOP("PhosphorControl::ModuleHost", "Desktop"), "preferences-desktop", 30},
    {"input", QT_TRANSLATE_NOOP("PhosphorControl::ModuleHost", "Input"), "preferences-desktop-peripherals", 40},
    {"apps", QT_TRANSLATE_NOOP("PhosphorControl::ModuleHost", "Apps"), "preferences-desktop-default-applications", 50},
    {"system", QT_TRANSLATE_NOOP("PhosphorControl::ModuleHost", "System"), "preferences-system", 60},
};

// Stands in for a page whose module has not loaded, and for the structural
// category and module nodes. The module page placeholders show
// ModulePage.qml, which reads the ModulePlaceholderPage members to say
// why the module is not there and to offer a retry.
class ModuleHostPlaceholderPage final : public ModulePlaceholderPage
{
    Q_OBJECT

public:
    ModuleHostPlaceholderPage(const QString& id, ModuleHost* host, QString moduleId, QString moduleName,
                              QObject* parent)
        : ModulePlaceholderPage(id, parent)
        , m_host(host)
        , m_moduleId(std::move(moduleId))
        , m_moduleName(std::move(moduleName))
    {
        if (m_host && !m_moduleId.isEmpty()) {
            connect(m_host, &ModuleHost::moduleStateChanged, this, [this](const QString& changed) {
                if (changed == m_moduleId) {
                    Q_EMIT moduleStateChanged();
                }
            });
            connect(m_host, &ModuleHost::hostDisplayNameChanged, this, &ModulePlaceholderPage::moduleStateChanged);
            connect(m_host, &QObject::destroyed, this, &ModulePlaceholderPage::moduleStateChanged);
        }
    }

    QString moduleName() const override
    {
        return m_moduleName;
    }
    bool failed() const override
    {
        return m_host && m_host->state(m_moduleId) == ModuleHost::ModuleState::Failed;
    }
    bool disabledAfterCrash() const override
    {
        return m_host && m_host->state(m_moduleId) == ModuleHost::ModuleState::DisabledAfterCrash;
    }
    QString hostDisplayName() const override
    {
        return m_host ? m_host->hostDisplayName() : QString();
    }
    QString reason() const override
    {
        return m_host ? m_host->stateReason(m_moduleId) : QString();
    }
    // Also true for a module that is still Available: it is on screen
    // without having loaded when the navigation hook could not load it (the
    // hook is held by another component, or another module was loading), and
    // retry() loads it.
    bool canRetry() const override
    {
        return m_host
            && (m_host->canRetry(m_moduleId) || m_host->state(m_moduleId) == ModuleHost::ModuleState::Available);
    }

    void retry() override
    {
        if (m_host) {
            m_host->retryModule(m_moduleId);
        }
    }

private:
    QPointer<ModuleHost> m_host;
    QString m_moduleId;
    QString m_moduleName;
};

// Synthesized diagnostic page controller for a module refused by PluginCatalog
// before loading (Qt version, ApiVersion, or ABI stamp mismatch).
class RefusedModulePlaceholderPage final : public ModulePlaceholderPage
{
    Q_OBJECT

public:
    RefusedModulePlaceholderPage(const QString& id, ModuleHost* host, QString title, QString reason, QObject* parent)
        : ModulePlaceholderPage(id, parent)
        , m_host(host)
        , m_title(std::move(title))
        , m_reason(std::move(reason))
    {
        if (m_host) {
            connect(m_host, &ModuleHost::hostDisplayNameChanged, this, &ModulePlaceholderPage::moduleStateChanged);
            connect(m_host, &QObject::destroyed, this, &ModulePlaceholderPage::moduleStateChanged);
        }
    }

    void updateReason(const QString& reason)
    {
        if (m_reason == reason) {
            return;
        }
        m_reason = reason;
        Q_EMIT moduleStateChanged();
    }

    QString moduleName() const override
    {
        return m_title;
    }
    bool failed() const override
    {
        return false;
    }
    bool disabledAfterCrash() const override
    {
        return false;
    }
    bool incompatible() const override
    {
        return true;
    }
    QString hostDisplayName() const override
    {
        return m_host ? m_host->hostDisplayName() : QString();
    }
    QString reason() const override
    {
        return m_reason;
    }
    bool canRetry() const override
    {
        return false;
    }
    void retry() override
    {
    }

private:
    QPointer<ModuleHost> m_host;
    QString m_title;
    QString m_reason;
};

} // namespace

struct ModuleHost::Module
{
    /// As parsed. Where the host puts the module never changes it.
    ModuleMetadata metadata;
    /// The metadata as scanned, to notice a module that changed on disk
    /// between start() and its first load.
    QJsonObject rawMetadata;
    ModuleState state = ModuleState::Available;
    QString reason;
    /// Whether a Failed state may be retried (canRetry).
    bool retryable = true;
    /// Counts its transitions, so the code announcing one notices when a slot
    /// of that announcement made another.
    quint64 transitions = 0;
    /// The category the module's node went under, empty when it is nested
    /// under another module.
    QString category;
    /// The module node it is nested under, empty for its category.
    QString nodeParent;
    bool nodeRegistered = false;
    /// False once the catalog stopped offering a module that never loaded.
    /// Its extensions are then inactive, as if it were not installed.
    bool installed = true;
    QStringList boundPages;
    /// The pages it omitted when it loaded (ModuleContext::omitPage), with
    /// their local descendants, scoped, in its metadata's order.
    QStringList omittedPages;
    /// Its headless domains, in the order it registered them. One deleted
    /// while it loaded, or refused by the application, is a null entry.
    QList<QPointer<StagingDomain>> domains;
    /// Its search providers, kept when it loaded. One that is a QObject and
    /// was deleted since is skipped.
    QList<ModuleContext::SearchProviderRegistration> searchProviders;
    struct Extension
    {
        QPointer<StagingDomain> domain;
        QUrl qmlSource;
        /// Registered with the controller, which happens once the extension
        /// is active and so has a page to count toward.
        bool registered = false;
    };
    /// The sections it registered while loading, by local extension id.
    QHash<QString, Extension> extensions;
    /// Scoped page id → the switch it gave that page (ModuleContext::
    /// setPageToggle). A deleted one reads null.
    QHash<QString, QPointer<PageToggle>> pageToggles;
    /// Its notices, in the order it registered them.
    QList<QPointer<Notice>> notices;
    QPointer<Notice> unsavedChangesMessage;
    /// Its sidebar header, shown only for the primary module.
    std::optional<ModuleContext::SidebarHeaderRegistration> sidebarHeader;
    /// True once IControlModulePrepare::prepare() has completed for this module.
    bool prepared = false;
    /// Header controls contributed during prepare or load.
    QList<ModuleContext::HeaderControlRegistration> headerControls;
    /// Legacy page aliases registered at runtime during prepare or load.
    QList<QPair<QString, QString>> runtimePageAliases;
    /// Static shortcut reference entries registered during prepare or load.
    QList<ShortcutReferenceEntry> shortcutEntries;
    /// Dynamic shortcut reference providers registered during prepare or load.
    QList<ModuleContext::ShortcutProviderRegistration> shortcutProviders;
    /// Optional runtime release notes source registered during prepare or load.
    std::optional<ReleaseNotesSource> releaseNotes;
    /// Editable shortcut table providers registered during prepare or load.
    QList<ModuleContext::ShortcutTableProviderRegistration> shortcutTableProviders;
    /// Config files registered during prepare or load.
    QList<ConfigFileEntry> configFiles;
};

struct ModuleHost::RefusedEntry
{
    QString id;
    QString title;
    QString icon;
    QString category;
    QString reason;
    QString filePath;
    QPointer<RefusedModulePlaceholderPage> controller;
    bool visible = false;
    QString version;
    QString appName;
};

struct ModuleHost::ResolvedShortcut
{
    QString moduleId;
    ShortcutReferenceEntry entry;

    bool operator==(const ResolvedShortcut&) const = default;
};

// The one provider the host keeps in its SearchController: every placed
// module's static search entries, each active extension as a section of the
// page it is on, at an anchor that is its scoped id, and the entries of the
// loaded modules' own providers. One provider rather than static entries and a
// provider per module, because SearchController can drop no static entry, and
// lists entries in the order it was handed them, which breaks score ties and
// decides what a limit cuts. Here every entry comes in the order of its page in
// the sidebar: the page's own entries, then its sections, then what providers
// list for it, a module's before those of the modules after it in the sidebar.
// Actions, which have no page, come last.
//
// A page whose module failed or was turned off after a crash shows that
// module's placeholder, so nothing on it is listed, a section included. A
// section of a module that failed or was turned off stays: its slot shows the
// module's error card in the section's place, at the same anchor.
//
// The host owns it and takes it out of the controller as it goes, so nothing
// here runs once the host is gone.
class ModuleHost::ModuleSearch final : public ISearchProvider
{
public:
    explicit ModuleSearch(const ModuleHost& host)
        : m_host(host)
    {
    }

    QVector<SearchEntry> searchEntries() const override
    {
        QVector<SearchEntry> entries;
        if (!m_host.m_controller) {
            return entries;
        }
        const QList<const PageRegistry::Entry*> pages = m_host.m_controller->registry()->pagesInTreeOrder();
        QHash<QString, qsizetype> position;
        position.reserve(pages.size());
        for (qsizetype i = 0; i < pages.size(); ++i) {
            position.insert(pages.at(i)->id, i);
        }
        QList<QVector<SearchEntry>> byPage(pages.size());
        // Actions, which have no page, after every page's entries. Every
        // other entry is placed on a page in the sidebar: the loops below
        // leave out one whose page is not there.
        QVector<SearchEntry> rest;
        const auto place = [&position, &byPage, &rest](SearchEntry&& entry) {
            const auto at =
                entry.kind == SearchEntry::Kind::Action ? position.cend() : position.constFind(entry.pageId);
            if (at == position.cend()) {
                rest.append(std::move(entry));
            } else {
                byPage[*at].append(std::move(entry));
            }
        };
        // A page its module omitted is not in this host, so nothing on it is
        // listed either.
        const auto shown = [this](const QString& pageId) {
            const std::shared_ptr<Module> owner = m_host.m_modules.value(m_host.owningModule(pageId));
            return owner && (owner->state == ModuleState::Loaded || owner->state == ModuleState::Available)
                && !owner->omittedPages.contains(pageId);
        };
        // A group of a module's metadata, which shows no page.
        const auto isGroup = [this](const QString& pageId) {
            const QString owner = m_host.owningModule(pageId);
            const std::shared_ptr<Module> module = m_host.m_modules.value(owner);
            const ModulePageMetadata* const page =
                module ? module->metadata.page(pageId.mid(owner.size() + 1)) : nullptr;
            return page && page->group;
        };

        // The placed modules in sidebar order, by their node.
        QList<const Module*> modules;
        for (auto it = m_host.m_modules.cbegin(); it != m_host.m_modules.cend(); ++it) {
            if (it.value()->nodeRegistered) {
                modules.append(it.value().get());
            }
        }
        std::sort(modules.begin(), modules.end(), [&position](const Module* a, const Module* b) {
            return position.value(a->metadata.id, -1) < position.value(b->metadata.id, -1);
        });

        for (const Module* module : std::as_const(modules)) {
            for (const ModuleSearchEntryMetadata& item : module->metadata.search) {
                // A row of a section on another module's page goes with
                // that section, below.
                if (!item.extension.isEmpty()) {
                    continue;
                }
                SearchEntry entry;
                entry.kind = item.section ? SearchEntry::Kind::Section : SearchEntry::Kind::Setting;
                entry.pageId = pageId(module->metadata.id, item.page);
                entry.anchor = item.anchor;
                entry.title = item.title;
                entry.keywords = item.keywords;
                entry.advancedOnly = item.advancedOnly;
                // A page not in the registry yet, as while the module is
                // being placed, has nothing to open: SearchController would
                // drop the entry with a warning.
                if (position.contains(entry.pageId) && shown(entry.pageId)) {
                    place(std::move(entry));
                }
            }
        }

        // Only when this host's sections are the ones ExtensionSlots show.
        if (m_host.m_holdsExtensionProvider) {
            for (auto it = m_host.m_extensionsByPage.cbegin(); it != m_host.m_extensionsByPage.cend(); ++it) {
                if (!shown(it.key())) {
                    continue;
                }
                for (const ActiveExtension& active : it.value()) {
                    const std::shared_ptr<Module> module = m_host.m_modules.value(active.moduleId);
                    const ModuleExtensionMetadata* const declared =
                        module ? module->metadata.extension(active.localId) : nullptr;
                    SearchEntry entry;
                    entry.kind = SearchEntry::Kind::Section;
                    entry.pageId = it.key();
                    entry.anchor = pageId(active.moduleId, active.localId);
                    entry.title = active.name;
                    entry.keywords = declared ? declared->keywords : QStringList();
                    place(std::move(entry));
                    if (!module) {
                        continue;
                    }
                    // The rows of the section, at their scoped anchors.
                    for (const ModuleSearchEntryMetadata& item : module->metadata.search) {
                        if (item.extension != active.localId) {
                            continue;
                        }
                        SearchEntry row;
                        row.kind = item.section ? SearchEntry::Kind::Section : SearchEntry::Kind::Setting;
                        row.pageId = it.key();
                        row.anchor = pageId(active.moduleId, item.anchor);
                        row.title = item.title;
                        row.keywords = item.keywords;
                        row.advancedOnly = item.advancedOnly;
                        place(std::move(row));
                    }
                }
            }
        }

        for (const Module* module : std::as_const(modules)) {
            if (module->state != ModuleState::Loaded || module->searchProviders.isEmpty()) {
                continue;
            }
            // The pages its metadata says it extends, and of those the pages
            // where one of its extensions is active, while this host's
            // sections are the ones ExtensionSlots show. On a page it extends
            // where none is, a refused extension's target say, its entries
            // would lead the user to nothing of the module's.
            QSet<QString> declared;
            for (const ModuleExtensionMetadata& extension : module->metadata.extensions) {
                declared.insert(extension.target);
            }
            QSet<QString> extended;
            if (m_host.m_holdsExtensionProvider) {
                for (auto it = m_host.m_extensionsByPage.cbegin(); it != m_host.m_extensionsByPage.cend(); ++it) {
                    const bool onPage = std::any_of(it->cbegin(), it->cend(), [module](const ActiveExtension& active) {
                        return active.moduleId == module->metadata.id;
                    });
                    if (onPage) {
                        extended.insert(it.key());
                    }
                }
            }
            for (const ModuleContext::SearchProviderRegistration& registration : module->searchProviders) {
                if (registration.isObject && !registration.object) {
                    continue;
                }
                const QVector<SearchEntry> provided = registration.provider->searchEntries();
                for (SearchEntry entry : provided) {
                    if (entry.kind == SearchEntry::Kind::Action) {
                        place(std::move(entry));
                        continue;
                    }
                    const bool own = m_host.owningModule(entry.pageId) == module->metadata.id;
                    if (!own && !declared.contains(entry.pageId)) {
                        // Another module's page, or the host's: once per page,
                        // not once per rebuild.
                        const QString key = module->metadata.id + QLatin1Char('\x1f') + entry.pageId;
                        if (!m_warned.contains(key)) {
                            m_warned.insert(key);
                            qCWarning(lcModuleHost).noquote()
                                << "ModuleHost: module" << module->metadata.id << "lists search entries on page"
                                << entry.pageId << "which is neither its own nor one it extends; they are left out";
                        }
                        continue;
                    }
                    // A group has no page to open, so SearchController would
                    // drop the entry. Once per page, as above.
                    if (isGroup(entry.pageId)) {
                        const QString key = module->metadata.id + QLatin1Char('\x1f') + entry.pageId;
                        if (!m_warned.contains(key)) {
                            m_warned.insert(key);
                            qCWarning(lcModuleHost).noquote()
                                << "ModuleHost: module" << module->metadata.id << "lists search entries on page"
                                << entry.pageId << "which is a group and shows no page. They are left out.";
                        }
                        continue;
                    }
                    // A page it extends with none of its sections on it, and
                    // one whose module is not installed, which is not in the
                    // sidebar: nothing of it to find there, and not an error.
                    if ((!own && !extended.contains(entry.pageId)) || !position.contains(entry.pageId)
                        || !shown(entry.pageId)) {
                        continue;
                    }
                    place(std::move(entry));
                }
            }
        }

        for (QVector<SearchEntry>& onPage : byPage) {
            entries.append(std::move(onPage));
        }
        entries.append(std::move(rest));
        return entries;
    }

private:
    const ModuleHost& m_host;
    /// The module and page pairs already warned about.
    mutable QSet<QString> m_warned;
};

// Holds back the host's invalidateSearch() calls while it runs, and makes one
// at its end when any was held back. It holds the SearchController's updates
// too (holdUpdates()), for what changes the index without the host asking: a
// page taking its place, its keywords. So a run of loads, or a module taking
// its place, rebuilds the index of a live query once.
struct ModuleHost::SearchBatch
{
    explicit SearchBatch(ModuleHost& host)
        : m_host(host)
        , m_search(host.m_search)
    {
        ++m_host.m_searchBatches;
        if (m_search) {
            m_search->holdUpdates();
        }
    }
    ~SearchBatch()
    {
        if (--m_host.m_searchBatches == 0 && std::exchange(m_host.m_searchStale, false)) {
            m_host.invalidateSearch();
        }
        if (m_search) {
            m_search->releaseUpdates();
        }
    }
    Q_DISABLE_COPY_MOVE(SearchBatch)

private:
    ModuleHost& m_host;
    /// The controller this holds, so the release pairs with the hold by
    /// construction. The host's own m_search would do as well, since it never
    /// changes once start() has begun (setSearchController refuses it), and
    /// both read null once the controller is destroyed.
    QPointer<SearchController> m_search;
};

PhosphorRegistry::PluginSeam ModuleHost::seam()
{
    return PhosphorRegistry::PluginSeam{QStringLiteral("control"), QStringLiteral(PhosphorControlModule_iid),
                                        ControlModuleApiVersion};
}

QString ModuleHost::pageId(const QString& moduleId, const QString& localPageId)
{
    return moduleId + QLatin1Char(':') + localPageId;
}

QString ModuleHost::categoryNodeId(const QString& categoryId)
{
    return CategoryPrefix + categoryId;
}

QString ModuleHost::refusedPageId(const QString& moduleId)
{
    return RefusedPrefix + moduleId;
}

QUrl ModuleHost::placeholderPageSource()
{
    return QUrl(QStringLiteral("qrc:/qt/qml/org/phosphor/control/qml/ModulePage.qml"));
}

ModuleHost::ModuleHost(ApplicationController* controller, QObject* parent)
    : QObject(parent)
    , m_controller(controller)
    , m_catalog(std::make_unique<PhosphorRegistry::PluginCatalog>(seam()))
    , m_loadRecord(std::make_unique<ModuleLoadRecord>())
    , m_shortcutTable(new ShortcutTableModel(this))
{
    if (!m_controller) {
        qFatal("ModuleHost: controller must not be null");
    }
    // First, so the backends are the controller's child ahead of everything
    // it adopts from a module (ModuleConfigBackends says why).
    m_configBackends = new ModuleConfigBackends(m_controller);
    connect(m_controller, &ApplicationController::configFilesChanged, this, &ModuleHost::configFilesChanged);
}

ModuleHost::~ModuleHost()
{
    // First, so a live query's results drop this host's entries at once and
    // the controller never asks a provider of a module this host loaded once
    // the host is gone.
    if (m_search && m_searchProvider) {
        m_search->unregisterProvider(m_searchProvider.get());
    }
    if (!m_controller) {
        return;
    }
    m_controller->clearNavigationHook(this);
    m_controller->clearExtensionProvider(this);
    m_controller->removeHeaderControlsForOwner(this);
    m_controller->removeConfigFilesForOwner(this);
    // The slots on those pages read the now empty provider. The sections'
    // domains stay registered and attached, so what they stage is still
    // applied and still marks its page. The config backends they write
    // through stay too: m_configBackends belongs to the controller. A host
    // that never held the provider showed no section, so it has no slot to
    // tell.
    if (!m_holdsExtensionProvider) {
        return;
    }
    const QStringList pages = m_extensionsByPage.keys();
    m_extensionsByPage.clear();
    for (const QString& page : pages) {
        m_controller->notifyExtensionsChanged(page);
    }
}

void ModuleHost::setSearchPaths(const QList<PhosphorRegistry::PluginSearchPath>& paths)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setSearchPaths after start() is ignored";
        return;
    }
    m_catalog->setSearchPaths(paths);
}

void ModuleHost::setSentinelPath(const QString& path)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setSentinelPath after start() is ignored";
        return;
    }
    m_loadRecord->setPath(path);
}

void ModuleHost::setConfigRedirect(const QString& directory)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setConfigRedirect after start() is ignored";
        return;
    }
    // Absolute, like the load record's path. Empty stays empty: no redirect.
    const QString absolute = directory.isEmpty() ? QString() : QDir(directory).absolutePath();
    if (!absolute.isEmpty() && QDir(absolute).isRoot()) {
        // Every file would land back where it already is.
        qCWarning(lcModuleHost)
            << "ModuleHost: setConfigRedirect to the filesystem root would redirect nothing, ignored";
        return;
    }
    if (m_configBackends) {
        m_configBackends->setRedirect(absolute);
    }
}

void ModuleHost::setLocale(const QLocale& locale)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setLocale after start() is ignored";
        return;
    }
    m_locale = locale;
}

void ModuleHost::setLiveReload(bool enabled)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setLiveReload after start() is ignored";
        return;
    }
    m_catalog->setLiveReload(enabled);
}

void ModuleHost::setSearchController(SearchController* search)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setSearchController after start() is ignored";
        return;
    }
    m_search = search;
}

void ModuleHost::setPrimaryModule(const QString& moduleId)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setPrimaryModule after start() is ignored";
        return;
    }
    m_primaryModule = moduleId;
}

void ModuleHost::setModulesPage(const QString& pageId, const QString& actionText)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setModulesPage after start() is ignored";
        return;
    }
    if (pageId.isEmpty() != actionText.isEmpty()) {
        qCWarning(lcModuleHost) << "ModuleHost: setModulesPage needs a page and the text of its button";
        return;
    }
    m_modulesPage = pageId;
    m_modulesPageAction = actionText;
}

void ModuleHost::setHostDisplayName(const QString& name)
{
    if (m_hostDisplayName == name) {
        return;
    }
    m_hostDisplayName = name;
    Q_EMIT hostDisplayNameChanged();
}

QString ModuleHost::hostDisplayName() const
{
    return m_hostDisplayName;
}

void ModuleHost::setPlaceholderPageSource(const QUrl& url)
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: setPlaceholderPageSource after start() is ignored";
        return;
    }
    if (!url.isEmpty() && (!url.isValid() || url.isRelative())) {
        qCWarning(lcModuleHost) << "ModuleHost: setPlaceholderPageSource requires an absolute URL or empty URL, ignored"
                                << url;
        return;
    }
    const QUrl previous = placeholderPageUrl();
    m_placeholderPageSource = url;
    if (placeholderPageUrl() != previous) {
        Q_EMIT placeholderPageUrlChanged();
    }
}

QUrl ModuleHost::placeholderPageUrl() const
{
    return m_placeholderPageSource.isEmpty() ? placeholderPageSource() : m_placeholderPageSource;
}

void ModuleHost::start()
{
    if (m_started) {
        qCWarning(lcModuleHost) << "ModuleHost: start() called twice";
        return;
    }
    if (!m_controller) {
        qCWarning(lcModuleHost) << "ModuleHost: start() called after the ApplicationController was destroyed";
        return;
    }
    m_started = true;
    m_starting = true;
    // QLocale() as it is now, not as it was when the host was made: the
    // application may set the default locale in between.
    if (!m_locale) {
        m_locale = QLocale();
    }
    m_collator = QCollator(*m_locale);

    for (const BaseCategory& base : BaseCategories) {
        const QString id = QString::fromLatin1(base.id);
        m_categories.insert(
            id,
            ModuleCategoryMetadata{id, QCoreApplication::translate("PhosphorControl::ModuleHost", base.name),
                                   QString::fromLatin1(base.icon), base.order});
    }

    m_loadRecord->restore();

    QStringList found;
    const QMetaObject::Connection collect =
        connect(m_catalog.get(), &PhosphorRegistry::PluginCatalog::pluginAdded, this, [&found](const QString& id) {
            found.append(id);
        });
    m_catalog->scan();
    disconnect(collect);
    std::sort(found.begin(), found.end());

    QList<std::shared_ptr<Module>> parsed;
    for (const QString& id : std::as_const(found)) {
        const std::shared_ptr<Module> module = parseModule(id);
        if (!module) {
            continue;
        }
        m_modules.insert(id, module);
        if (module->state == ModuleState::Available) {
            parsed.append(module);
        }
    }

    // A disabled module that is not installed now stays on the list, so it
    // comes back disabled if it is installed again (at the next start or
    // while the app runs). The list grows only by modules that crashed the app.

    {
        // Every page taking its place, each page's keywords and the host's
        // provider change the index: a query typed before start() is
        // answered again once for all of them, as addModule does for one
        // module.
        const SearchBatch batch(*this);
        placeModules(parsed);
        for (const std::shared_ptr<Module>& module : std::as_const(parsed)) {
            if (module->state == ModuleState::Available && m_loadRecord->isDisabled(module->metadata.id)) {
                disableAfterCrash(*module);
            }
        }
        syncRefusedModules();
        rebuildPageAliases();
        validateCounterpartsOf(parsed);

        resolveExtensions();
        m_holdsExtensionProvider =
            m_controller->setExtensionProvider(this, [this](const QString& pageId, const QString& slot) {
                return extensionsFor(pageId, slot);
            });
        if (!m_holdsExtensionProvider) {
            qCWarning(lcModuleHost) << "ModuleHost: another component answers extensionsFor, so no ExtensionSlot shows "
                                       "this host's sections, and search does not list them";
        }
        if (m_search) {
            for (const std::shared_ptr<Module>& module : std::as_const(parsed)) {
                indexModule(*module);
            }
            m_searchProvider = std::make_unique<ModuleSearch>(*this);
            m_search->registerProvider(m_searchProvider.get());
            connect(m_search.data(), &SearchController::queryChanged, this, &ModuleHost::loadOwedSearchProviders);
        }
    }

    connect(m_catalog.get(), &PhosphorRegistry::PluginCatalog::pluginAdded, this, &ModuleHost::onPluginAdded);
    connect(m_catalog.get(), &PhosphorRegistry::PluginCatalog::pluginRemoved, this, &ModuleHost::onPluginRemoved);
    connect(m_catalog.get(), &PhosphorRegistry::PluginCatalog::scanCompleted, this, &ModuleHost::syncRefusedModules);
    m_holdsNavigationHook = m_controller->setNavigationHook(this, [this](const QString& pageId) {
        onNavigation(pageId);
    });
    if (!m_holdsNavigationHook) {
        qCWarning(lcModuleHost) << "ModuleHost: another component holds the navigation hook, so opening a page loads "
                                   "neither its module nor the modules that extend it; call loadModule() instead";
    }

    // Announce what start() found, now that every placeholder and the hook
    // exist, so a slot reacting to it sees a complete sidebar. A slot can
    // move a module on (a retry), and transition() has then announced that
    // module itself. So what start() found is taken down first, and each
    // module is announced only while it is still as found.
    m_starting = false;
    const QPointer<ModuleHost> guard(this);
    updateModuleSummaries(true);
    if (!guard || !m_controller) {
        return;
    }
    struct Finding
    {
        QString id;
        std::shared_ptr<Module> module;
        quint64 transitions;
    };
    QList<Finding> findings;
    for (const QString& id : std::as_const(found)) {
        const std::shared_ptr<Module> module = m_modules.value(id);
        if (module && module->state != ModuleState::Available) {
            findings.append(Finding{id, module, module->transitions});
        }
    }
    // Run pre-load preparation across every Available module that declares
    // `"Prepare": true` before any finding slot, navigation, or search
    // provider can load a sibling module.
    prepareModules();
    if (!guard || !m_controller) {
        return;
    }
    const auto asFound = [this](const Finding& finding) {
        return m_modules.value(finding.id) == finding.module && finding.module->transitions == finding.transitions;
    };
    for (const Finding& finding : std::as_const(findings)) {
        if (!guard || !m_controller) {
            return;
        }
        if (!asFound(finding)) {
            continue;
        }
        const ModuleState state = finding.module->state;
        const QString reason = finding.module->reason;
        Q_EMIT moduleStateChanged(finding.id, state);
        if (!guard || !m_controller) {
            return;
        }
        if (state == ModuleState::Failed && asFound(finding)) {
            Q_EMIT moduleFailed(finding.id, reason);
        }
    }
    if (!guard || !m_controller) {
        return;
    }
    // A query typed before start(), or while its modules took their place:
    // its modules with providers load now that the sidebar is complete and
    // announced.
    loadOwedSearchProviders();
    if (guard) {
        updateModuleSummaries(true);
    }
    if (guard) {
        Q_EMIT modulesChanged();
    }
}

std::shared_ptr<ModuleHost::Module> ModuleHost::parseModule(const QString& moduleId)
{
    const std::optional<PhosphorRegistry::PluginMetadata> plugin = m_catalog->plugin(moduleId);
    if (!plugin) {
        return nullptr;
    }
    auto module = std::make_shared<Module>();
    module->rawMetadata = plugin->metaData;
    QStringList errors;
    QStringList warnings;
    // Only from start() on, which has fixed the locale.
    module->metadata = ModuleMetadata::parse(plugin->metaData, *m_locale, &errors, &warnings);
    for (const QString& warning : std::as_const(warnings)) {
        qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << moduleId << "metadata:" << warning;
    }
    if (!errors.isEmpty()) {
        // Recorded on the module before it is in m_modules, so transition()
        // would not find a listener-visible module yet. Set it directly; the
        // callers announce it.
        module->state = ModuleState::Failed;
        module->reason = QStringLiteral("invalid metadata: %1").arg(errors.join(QStringLiteral("; ")));
        module->retryable = false;
        qCWarning(lcModuleHost).noquote() << "ModuleHost: module" << moduleId << "failed:" << module->reason;
        return module;
    }
    mergeCategories(*module);
    return module;
}

void ModuleHost::mergeCategories(const Module& module)
{
    for (const ModuleCategoryMetadata& category : module.metadata.categories) {
        const auto existing = m_categories.constFind(category.id);
        if (existing == m_categories.cend()) {
            m_categories.insert(category.id, category);
            continue;
        }
        // The first definition stands: the built-in categories, then modules
        // in id order. Say so when a later one disagrees.
        if (existing->name != category.name || existing->icon != category.icon || existing->order != category.order) {
            qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << module.metadata.id << "defines category"
                                           << category.id << "differently from an earlier definition, which stands";
        }
    }
}

void ModuleHost::addModule(const QString& moduleId, const Module* previous)
{
    const std::shared_ptr<Module> module = parseModule(moduleId);
    if (!module) {
        return;
    }
    const QPointer<ModuleHost> guard(this);
    m_modules.insert(moduleId, module);
    if (module->state == ModuleState::Failed) {
        // Offered again and broken the same way: nothing changed, so nothing
        // is announced.
        const bool unchanged = previous && previous->state == module->state && previous->reason == module->reason
            && previous->retryable == module->retryable;
        updateModuleSummaries(true);
        if (!guard || !m_controller) {
            return;
        }
        if (!unchanged) {
            Q_EMIT moduleStateChanged(moduleId, module->state);
            if (!guard || !m_controller) {
                return;
            }
            Q_EMIT moduleFailed(moduleId, module->reason);
            if (!guard || !m_controller) {
                return;
            }
        }
        // Installed, though not placed: an extension aimed at it is refused
        // from now on, where one aimed at a module that is not installed is
        // only inactive.
        updateExtensions();
        if (guard) {
            updateModuleSummaries(true);
        }
        if (guard) {
            Q_EMIT modulesChanged();
        }
        return;
    }
    // A new module starts Available, which is not announced. One offered
    // again stays as it was last announced until placing it says otherwise,
    // so transition() announces only a real change: failing to place it for
    // the same reason as before says nothing.
    if (previous) {
        module->state = previous->state;
        module->reason = previous->reason;
        module->retryable = previous->retryable;
    }
    const quint64 transitions = module->transitions;
    {
        // Its node, each page taking its place and each page's keywords
        // change the index: a live query is answered again once for all of
        // them. Its static search entries are in it (ModuleSearch) before
        // anyone hears that it was placed.
        const SearchBatch batch(*this);
        placeModules({module});
        indexModule(*module);
        invalidateSearch();
    }
    // Its pages' counterparts, and those of pages already there that name
    // one of its pages, now that both ends are in the sidebar.
    validateCounterpartsOf({module});
    // Placed: its node is up, and nothing failed it on the way.
    const bool placed = module->nodeRegistered && module->transitions == transitions;
    if (placed) {
        if (const std::shared_ptr<RefusedEntry> refused = m_refusedPages.value(moduleId); refused && refused->visible) {
            m_controller->registry()->setPageHidden(refusedPageId(moduleId), true);
            refused->visible = false;
        }
    }
    if (placed && m_loadRecord->isDisabled(moduleId)) {
        disableAfterCrash(*module);
    } else if (placed && previous) {
        transition(*module, ModuleState::Available, QString());
    }
    if (!guard || !m_controller) {
        return;
    }
    rebuildPageAliases();
    if (!guard || !m_controller) {
        return;
    }
    updateModuleSummaries(true);
    if (!guard || !m_controller) {
        return;
    }
    if (placed && module->state == ModuleState::Available && module->metadata.prepare && !module->prepared
        && (!m_prepareRestricted || moduleId == m_prepareOnlyModule)) {
        prepareModule(moduleId);
    }
    if (!guard || !m_controller) {
        return;
    }

    // The new module can be the target that makes another module's extension
    // active, or extend pages itself.
    updateExtensions();
    // A page a slot opened while the module took its place, when nothing
    // could load, gets what opening it loads now: its own module, unless
    // that was turned off after a crash above, and what extends it.
    loadOwedNavigation();
    loadOwedExtenders();
    // With a query standing, a module with search providers loads at once, so
    // its entries are found. Also pays a query changed while it took its
    // place, which placeModules left owed.
    loadOwedSearchProviders();
    if (guard) {
        updateModuleSummaries(true);
    }
    if (guard) {
        Q_EMIT modulesChanged();
    }
}

void ModuleHost::onPluginAdded(const QString& moduleId)
{
    if (!m_controller) {
        return;
    }
    const std::shared_ptr<Module> existing = m_modules.value(moduleId);
    if (!existing) {
        addModule(moduleId);
        return;
    }
    if (existing->state == ModuleState::Available || existing->state == ModuleState::DisabledAfterCrash) {
        // Its file changed on disk while its library was not loaded. With the
        // same metadata the next load maps the new file, which fits the
        // placeholders. With other metadata it never can, so it fails now,
        // without mapping a library whose pages do not match the sidebar. A
        // load in progress checks the file it maps itself.
        const std::optional<PhosphorRegistry::PluginMetadata> plugin = m_catalog->plugin(moduleId);
        if (moduleId != m_loadingModule && plugin && plugin->metaData != existing->rawMetadata) {
            transition(*existing, ModuleState::Failed, MetadataChanged, false);
        }
        return;
    }
    // A loaded plugin is never offered again (PluginCatalog keeps its code).
    if (existing->state != ModuleState::Failed) {
        return;
    }
    // Offered again, its extensions count once more, whatever state the
    // checks below leave it in. Resolved again in every case, also for a
    // module that was never removed (its library did not load, and its file
    // was replaced): going back to Available takes its error card off the
    // pages it extends, and only this loads it for the one that is open.
    existing->installed = true;
    // Declared first, so it runs last: back to Available with a query
    // standing, it loads for its search providers like a module that just
    // arrived (addModule), once its extensions are resolved again.
    const auto loadOnceSettled = qScopeGuard([this] {
        loadOwedSearchProviders();
    });
    auto updateOnceSettled = qScopeGuard([this] {
        updateExtensions();
    });
    if (!existing->nodeRegistered) {
        // It was never placed (its metadata was invalid, an id it needs was
        // taken, or its node could not be placed), so it has no placeholders
        // yet. Read it again and place it if it can be now. addModule
        // resolves the extensions itself once it has kept the module. When
        // the catalog no longer has the plugin it keeps nothing, and the
        // guard resolves them instead, for the extensions that aimed at the
        // module.
        m_modules.remove(moduleId);
        addModule(moduleId, existing.get());
        if (m_modules.contains(moduleId)) {
            updateOnceSettled.dismiss();
        } else {
            updateModuleSummaries(true);
            Q_EMIT modulesChanged();
        }
        return;
    }
    if (m_catalog->isLoaded(moduleId)) {
        // It failed after its library was mapped (its registerInto broke the
        // contract, say), and PluginCatalog::load hands out that same code
        // for as long as the process runs, whatever file is on disk now. A
        // retry would run the old code and fail the same way. A library that
        // never loaded is not mapped, and goes on to be tried again below.
        transition(*existing, ModuleState::Failed,
                   QStringLiteral("its file was offered again after its code had been loaded, so the file now on "
                                  "disk can be used only after a restart"),
                   false);
        return;
    }
    // Offered again: its file changed while its library was not loaded, or it
    // was removed and installed again. Its placeholders are already in the
    // sidebar and cannot move, so it can be tried again only when its
    // metadata still matches them and all of them are there.
    const std::optional<PhosphorRegistry::PluginMetadata> plugin = m_catalog->plugin(moduleId);
    const auto allPlaced = [this, &existing] {
        for (const ModulePageMetadata& page : existing->metadata.pages) {
            if (!m_controller->registry()->hasPage(pageId(existing->metadata.id, page.id))) {
                return false;
            }
        }
        return true;
    };
    if (plugin && plugin->metaData == existing->rawMetadata && !allPlaced()) {
        // Back to the reason it failed in the first place (a removal in
        // between replaced it).
        transition(*existing, ModuleState::Failed, PageNotPlaced, false);
        return;
    }
    if (plugin && plugin->metaData == existing->rawMetadata) {
        if (m_loadRecord->isDisabled(moduleId)) {
            // Removing and reinstalling a module that crashed the app does not
            // turn it back on; only a retry does.
            disableAfterCrash(*existing);
        } else {
            transition(*existing, ModuleState::Available, QString());
            if (existing->state == ModuleState::Available && existing->metadata.prepare && !existing->prepared
                && (!m_prepareRestricted || moduleId == m_prepareOnlyModule)) {
                prepareModule(moduleId);
            }
        }
    } else {
        transition(*existing, ModuleState::Failed, MetadataChanged, false);
    }
}

void ModuleHost::onPluginRemoved(const QString& moduleId)
{
    if (!m_controller) {
        return;
    }
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return;
    }
    if (module->state == ModuleState::Loaded) {
        qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << moduleId
                                       << "was removed; it keeps running the code it loaded until the app restarts";
        return;
    }
    if (moduleId == m_loadingModule) {
        // A rescan reached while the module's code runs in its load (a
        // nested event loop in registerInto). Its library is mapped, and the
        // load settles its state: failing it here would be overwritten by a
        // load that succeeds, which would then run with its extensions
        // inactive. A load that fails withdraws it then (loadModule's
        // failLoad), as this would have.
        qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << moduleId
                                       << "was removed while it loaded; the load goes on, and what it loads keeps "
                                          "running until the app restarts";
        return;
    }
    withdrawModule(*module);
}

void ModuleHost::withdrawModule(Module& module)
{
    // Its sections leave the pages they extend, and the extensions aimed at
    // its pages go quiet, as for a module that was never installed. Done
    // before the transition, so the pages are not told about an error card
    // for a section that is about to go.
    if (module.installed) {
        module.installed = false;
        updateExtensions();
    }
    const bool hadHeaderControls = !module.headerControls.isEmpty();
    if (hadHeaderControls) {
        module.headerControls.clear();
        if (m_controller) {
            m_controller->removeHeaderControls(module.metadata.id, this);
        }
    }
    if (!module.notices.isEmpty()) {
        const QList<QPointer<Notice>> notices = std::exchange(module.notices, {});
        if (m_controller) {
            for (const QPointer<Notice>& notice : notices) {
                if (notice) {
                    m_controller->removeNotice(notice.data());
                }
            }
        }
    }
    module.runtimePageAliases.clear();
    const bool hadShortcuts = !module.shortcutEntries.isEmpty() || !module.shortcutProviders.isEmpty();
    module.shortcutEntries.clear();
    module.shortcutProviders.clear();
    const bool hadShortcutTable = !module.shortcutTableProviders.isEmpty();
    module.shortcutTableProviders.clear();
    if (!module.configFiles.isEmpty()) {
        module.configFiles.clear();
        if (m_controller) {
            m_controller->removeConfigFiles(module.metadata.id, this);
        }
    }
    const bool hadReleaseNotes = module.releaseNotes.has_value();
    module.releaseNotes.reset();

    transition(module, ModuleState::Failed, FileRemoved, false);
    rebuildPageAliases();
    if (hadHeaderControls) {
        Q_EMIT headerControlsChanged();
    }
    if (hadShortcuts) {
        rebuildShortcutReferences(true);
    }
    if (hadShortcutTable) {
        rebuildShortcutTable();
    }
    if (hadReleaseNotes) {
        Q_EMIT releaseNotesChanged();
    }
}

void ModuleHost::syncRefusedModules()
{
    if (!m_controller) {
        return;
    }
    const QList<PhosphorRegistry::RefusedPlugin> currentRefused = m_catalog->refused();
    const QLocale locale = m_locale.value_or(QLocale());

    QSet<QString> activeRefusedIds;
    for (const PhosphorRegistry::RefusedPlugin& refused : currentRefused) {
        const QString id = refused.id;
        if (!isValidRefusedModuleId(id) || activeRefusedIds.contains(id)) {
            continue;
        }
        // Already represented by a placed or installed module.
        if (const std::shared_ptr<Module> existing = m_modules.value(id);
            existing && (existing->nodeRegistered || existing->installed)) {
            continue;
        }
        activeRefusedIds.insert(id);

        const QJsonObject pluginMeta = QPluginLoader(refused.filePath).metaData();
        const QJsonObject own = pluginMeta.value(QLatin1String("MetaData")).toObject();

        QString title = localizedStringFromJson(own, QLatin1String("Name"), locale);
        if (title.isEmpty()) {
            title = id;
        }
        QString icon = own.value(QLatin1String("Icon")).toString();
        if (icon.isEmpty()) {
            icon = QStringLiteral("dialog-warning");
        }
        QString category = own.value(QLatin1String("Category")).toString();
        if (category.isEmpty() || !m_categories.contains(category)) {
            category = DefaultCategory;
        }
        const QString version = own.value(QLatin1String("Version")).toString();
        // parse() did not check it, since it reads no module that is refused.
        QString appName = own.value(QLatin1String("AppName")).toString();
        if (!ModuleMetadataKeys::isValidAppName(appName)) {
            appName.clear();
        }

        const QString pageId = refusedPageId(id);
        if (const std::shared_ptr<RefusedEntry> entry = m_refusedPages.value(id)) {
            entry->reason = refused.reason;
            entry->filePath = refused.filePath;
            entry->version = version;
            entry->appName = appName;
            if (entry->controller) {
                entry->controller->updateReason(refused.reason);
            }
            if (!entry->visible) {
                m_controller->registry()->setPageHidden(pageId, false);
                entry->visible = true;
            }
            continue;
        }

        const bool primary = !m_primaryModule.isEmpty() && id == m_primaryModule;
        QString parentId;
        qsizetype slot = -1;
        if (primary) {
            slot = primaryPageSlot();
        } else {
            ensureCategoryNode(category);
            parentId = categoryNodeId(category);
        }

        auto placeholder = std::make_unique<RefusedModulePlaceholderPage>(pageId, this, title, refused.reason, nullptr);
        PageRegistry::Entry pageEntry;
        pageEntry.id = pageId;
        pageEntry.parentId = parentId;
        pageEntry.title = title;
        pageEntry.iconSource = icon;
        pageEntry.qmlSource = placeholderPageUrl();
        pageEntry.passesContext = true;
        pageEntry.controller = placeholder.get();
        if (!m_controller->registry()->registerPage(std::move(pageEntry), slot)) {
            continue;
        }
        RefusedModulePlaceholderPage* const rawController = placeholder.release();
        rawController->setParent(m_controller.data());

        auto entry = std::make_shared<RefusedEntry>();
        entry->id = id;
        entry->title = title;
        entry->icon = icon;
        entry->category = category;
        entry->reason = refused.reason;
        entry->filePath = refused.filePath;
        entry->controller = rawController;
        entry->visible = true;
        entry->version = version;
        entry->appName = appName;
        m_refusedPages.insert(id, std::move(entry));
    }

    for (auto it = m_refusedPages.begin(); it != m_refusedPages.end(); ++it) {
        if (!activeRefusedIds.contains(it.key()) && it.value()->visible) {
            m_controller->registry()->setPageHidden(refusedPageId(it.key()), true);
            it.value()->visible = false;
        }
    }

    const bool changed = currentRefused.size() != m_lastRefused.size()
        || !std::equal(currentRefused.cbegin(), currentRefused.cend(), m_lastRefused.cbegin(),
                       [](const PhosphorRegistry::RefusedPlugin& a, const PhosphorRegistry::RefusedPlugin& b) {
                           return a.filePath == b.filePath && a.id == b.id && a.reason == b.reason;
                       });
    if (changed) {
        m_lastRefused = currentRefused;
        if (!m_starting) {
            const QPointer<ModuleHost> guard(this);
            updateModuleSummaries(true);
            if (guard) {
                Q_EMIT refusedModulesChanged();
            }
        }
    } else if (!m_starting) {
        updateModuleSummaries(true);
    }
}

void ModuleHost::setPrepareOnlyModule(const QString& moduleId)
{
    m_prepareRestricted = true;
    m_prepareOnlyModule = moduleId;
}

QStringList ModuleHost::validatePrepareContext(const ModulePrepareContext& context) const
{
    QStringList errors = context.m_errors;
    for (const QPointer<Notice>& notice : std::as_const(context.m_notices)) {
        if (!notice) {
            errors.append(QStringLiteral("a notice was deleted during preparation"));
        }
    }
    for (const ModuleContext::HeaderControlRegistration& control : std::as_const(context.m_headerControls)) {
        if (control.hasObject && !control.object) {
            errors.append(QStringLiteral("a header control's object was deleted during preparation"));
        }
    }
    for (const ModuleContext::ShortcutProviderRegistration& provider : std::as_const(context.m_shortcutProviders)) {
        if (provider.isObject && !provider.object) {
            errors.append(QStringLiteral("a shortcut reference provider was deleted during preparation"));
        }
    }
    for (const ModuleContext::ShortcutTableProviderRegistration& provider :
         std::as_const(context.m_shortcutTableProviders)) {
        if (provider.isObject && !provider.object) {
            errors.append(QStringLiteral("a shortcut table provider was deleted during preparation"));
        }
        if (provider.hasNotifier && !provider.notifier) {
            errors.append(QStringLiteral("a shortcut table provider's notifier was deleted during preparation"));
        }
    }
    return errors;
}

void ModuleHost::probePrepareShortcutProviders(const ModulePrepareContext& context) const
{
    for (const ModuleContext::ShortcutProviderRegistration& provider : std::as_const(context.m_shortcutProviders)) {
        if (!provider.isObject || provider.object) {
            (void)provider.provider->shortcutReferences();
        }
    }
    for (const ModuleContext::ShortcutTableProviderRegistration& provider :
         std::as_const(context.m_shortcutTableProviders)) {
        if (!provider.isObject || provider.object) {
            (void)provider.provider->shortcutTableEntries();
        }
    }
}

void ModuleHost::probeContextShortcutProviders(const ModuleContext& context) const
{
    for (const ModuleContext::ShortcutProviderRegistration& provider : std::as_const(context.m_shortcutProviders)) {
        if (!provider.isObject || provider.object) {
            (void)provider.provider->shortcutReferences();
        }
    }
    for (const ModuleContext::ShortcutTableProviderRegistration& provider :
         std::as_const(context.m_shortcutTableProviders)) {
        if (!provider.isObject || provider.object) {
            (void)provider.provider->shortcutTableEntries();
        }
    }
}

ModuleHost::CommittedPrepare ModuleHost::commitPrepareContext(Module& module, const ModulePrepareContext& context)
{
    CommittedPrepare committed;
    const QString& moduleId = module.metadata.id;
    for (const QPointer<Notice>& notice : std::as_const(context.m_notices)) {
        if (notice && !module.notices.contains(notice)) {
            module.notices.append(notice);
            m_controller->addNotice(notice.data());
        }
    }
    for (const ModuleContext::HeaderControlRegistration& control : std::as_const(context.m_headerControls)) {
        if (control.hasObject && !control.object) {
            continue;
        }
        if (m_controller->addHeaderControl(moduleId, control.qmlSource, control.object.data(), control.order, this)) {
            module.headerControls.append(control);
            committed.addedHeaderControl = true;
            if (control.object) {
                connect(control.object.data(), &QObject::destroyed, this, &ModuleHost::headerControlsChanged,
                        static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
            }
        }
    }
    if (!context.m_pageAliases.isEmpty()) {
        module.runtimePageAliases.append(context.m_pageAliases);
        committed.addedAliases = true;
    }
    if (!context.m_shortcutEntries.isEmpty() || !context.m_shortcutProviders.isEmpty()) {
        module.shortcutEntries.append(context.m_shortcutEntries);
        module.shortcutProviders.append(context.m_shortcutProviders);
        for (const ModuleContext::ShortcutProviderRegistration& provider : std::as_const(context.m_shortcutProviders)) {
            if (provider.isObject && provider.object) {
                connect(provider.object.data(), &QObject::destroyed, this, &ModuleHost::refreshShortcutReferences,
                        static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
            }
        }
        committed.addedShortcuts = true;
    }
    if (!context.m_shortcutTableProviders.isEmpty()) {
        module.shortcutTableProviders.append(context.m_shortcutTableProviders);
        committed.addedShortcutTable = true;
    }
    for (const ConfigFileEntry& fileEntry : std::as_const(context.m_configFiles)) {
        if (m_controller->registerConfigFile(fileEntry, this)) {
            module.configFiles.append(fileEntry);
        }
    }
    for (const auto& update : std::as_const(context.m_configFileErrorUpdates)) {
        if (m_controller->updateConfigFileError(moduleId, update.first, update.second)) {
            for (ConfigFileEntry& stored : module.configFiles) {
                if (stored.filePath == update.first) {
                    stored.error = update.second;
                    stored.hasError = !update.second.isEmpty();
                }
            }
        }
    }
    if (context.m_releaseNotes.has_value()) {
        module.releaseNotes = context.m_releaseNotes;
        committed.addedReleaseNotes = true;
    }
    return committed;
}

void ModuleHost::prepareModules()
{
    if (!m_controller) {
        return;
    }
    QList<std::shared_ptr<Module>> toPrepare;
    for (auto it = m_modules.cbegin(); it != m_modules.cend(); ++it) {
        const std::shared_ptr<Module>& module = it.value();
        if (m_prepareRestricted && module->metadata.id != m_prepareOnlyModule) {
            continue;
        }
        if (module->nodeRegistered && module->installed && module->state == ModuleState::Available
            && module->metadata.prepare && !module->prepared) {
            toPrepare.append(module);
        }
    }
    if (toPrepare.isEmpty()) {
        return;
    }
    std::sort(toPrepare.begin(), toPrepare.end(), [](const auto& a, const auto& b) {
        if (a->metadata.prepareOrder != b->metadata.prepareOrder) {
            return a->metadata.prepareOrder < b->metadata.prepareOrder;
        }
        return a->metadata.id < b->metadata.id;
    });
    const QPointer<ModuleHost> guard(this);
    {
        const QScopedValueRollback preparing(m_preparingModules, true);
        for (const std::shared_ptr<Module>& module : std::as_const(toPrepare)) {
            if (!guard || !m_controller) {
                return;
            }
            if (module->state == ModuleState::Available && !module->prepared) {
                prepareModule(module->metadata.id);
            }
        }
    }
    if (!guard || !m_controller) {
        return;
    }
    loadOwedNavigation();
    if (!guard || !m_controller) {
        return;
    }
    loadOwedExtenders();
    if (!guard || !m_controller) {
        return;
    }
    if (m_searchProvidersOwed) {
        loadOwedSearchProviders();
    }
}

bool ModuleHost::prepareModule(const QString& moduleId, QString* errorString)
{
    const auto fail = [errorString](const QString& message) {
        if (errorString) {
            *errorString = message;
        }
        return false;
    };
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return fail(QStringLiteral("no module %1").arg(moduleId));
    }
    if (module->prepared) {
        return true;
    }
    if (module->state != ModuleState::Available) {
        return fail(module->reason);
    }
    if (!canLoadNow(moduleId, errorString, true)) {
        return false;
    }
    if (m_loadRecord->isDisabled(moduleId)) {
        disableAfterCrash(*module);
        return module->prepared || fail(module->reason);
    }
    if (!m_catalog->plugin(moduleId)) {
        withdrawModule(*module);
        return fail(FileRemoved);
    }

    const QPointer<ModuleHost> guard(this);
    m_loadingModule = moduleId;
    const bool recorded = m_loadRecord->recordLoading(moduleId);
    const auto finishLoading = [this, recorded]() {
        m_loadRecord->clearLoading(m_loadingModule, recorded);
        m_loadingModule.clear();
    };
    const auto failPrepare = [this, &guard, &module, &moduleId, &fail, &finishLoading](const QString& reason,
                                                                                       bool retryable) {
        finishLoading();
        const bool withdrawn = !m_catalog->plugin(moduleId);
        if (withdrawn) {
            withdrawModule(*module);
        } else {
            transition(*module, ModuleState::Failed, reason, retryable);
        }
        if (!m_preparingModules && guard && m_controller) {
            loadOwedNavigation();
            if (guard && m_controller) {
                loadOwedExtenders();
            }
            if (guard && m_controller && m_searchProvidersOwed) {
                loadOwedSearchProviders();
            }
        }
        return module->prepared || fail(withdrawn ? FileRemoved : reason);
    };

    QString loadError;
    QObject* const root = m_catalog->load(moduleId, &loadError);
    if (!root) {
        return failPrepare(loadError, !m_catalog->isLoaded(moduleId));
    }
    if (!qobject_cast<IControlModule*>(root)) {
        return failPrepare(QStringLiteral("its root object does not implement IControlModule"), false);
    }
    auto* const preparable = qobject_cast<IControlModulePrepare*>(root);
    if (!preparable) {
        return failPrepare(QStringLiteral("its metadata says \"Prepare\": true, but its root object does not implement "
                                          "IControlModulePrepare"),
                           false);
    }
    const std::optional<PhosphorRegistry::PluginMetadata> offered = m_catalog->plugin(moduleId);
    if (!offered || offered->metaData != module->rawMetadata) {
        return failPrepare(offered ? MetadataChanged : FileRemoved, false);
    }

    ModulePrepareContext context(this, module->metadata);
    preparable->prepare(context);

    const QStringList errors = validatePrepareContext(context);
    if (!errors.isEmpty()) {
        return failPrepare(errors.join(QStringLiteral("; ")), true);
    }

    // Probe newly registered shortcut providers once while the crash sentinel
    // still names this module, mirroring search providers.
    probePrepareShortcutProviders(context);
    m_loadRecord->clearLoading(m_loadingModule, recorded);
    module->prepared = true;

    const CommittedPrepare committed = commitPrepareContext(*module, context);
    m_loadingModule.clear();

    if (committed.addedAliases) {
        rebuildPageAliases();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (committed.addedShortcuts) {
        rebuildShortcutReferences(true);
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (committed.addedShortcutTable) {
        rebuildShortcutTable();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (committed.addedHeaderControl) {
        Q_EMIT headerControlsChanged();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (committed.addedReleaseNotes) {
        Q_EMIT releaseNotesChanged();
        if (!guard || !m_controller) {
            return true;
        }
    }
    Q_EMIT modulePrepared(moduleId);
    if (!guard || !m_controller) {
        return true;
    }
    if (!m_preparingModules) {
        loadOwedNavigation();
        if (guard && m_controller) {
            loadOwedExtenders();
        }
        if (guard && m_controller && m_searchProvidersOwed) {
            loadOwedSearchProviders();
        }
    }
    qCInfo(lcModuleHost).noquote() << "ModuleHost: prepared module" << moduleId;
    return true;
}

void ModuleHost::rebuildPageAliases()
{
    QList<const Module*> ordered;
    for (auto it = m_modules.cbegin(); it != m_modules.cend(); ++it) {
        const Module& module = *it.value();
        if (module.nodeRegistered && module.installed && module.state != ModuleState::Failed) {
            ordered.append(&module);
        }
    }
    std::sort(ordered.begin(), ordered.end(), [this](const Module* a, const Module* b) {
        const bool aPrimary = isPrimary(*a);
        const bool bPrimary = isPrimary(*b);
        if (aPrimary != bPrimary) {
            return aPrimary;
        }
        if (a->metadata.prepareOrder != b->metadata.prepareOrder) {
            return a->metadata.prepareOrder < b->metadata.prepareOrder;
        }
        return a->metadata.id < b->metadata.id;
    });

    QHash<QString, QString> next;
    const auto insertAlias = [&next](const QString& moduleId, const QString& alias, const QString& target) {
        const auto existing = next.constFind(alias);
        if (existing != next.cend()) {
            if (*existing != target) {
                qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << moduleId << "defines page alias" << alias
                                               << "->" << target << "which is already mapped to" << *existing;
            }
            return;
        }
        next.insert(alias, target);
    };

    for (const Module* module : std::as_const(ordered)) {
        QStringList metaKeys = module->metadata.pageAliases.keys();
        std::sort(metaKeys.begin(), metaKeys.end());
        for (const QString& alias : std::as_const(metaKeys)) {
            insertAlias(module->metadata.id, alias, module->metadata.pageAliases.value(alias));
        }
        for (const auto& pair : module->runtimePageAliases) {
            insertAlias(module->metadata.id, pair.first, pair.second);
        }
    }

    if (next == m_resolvedPageAliases) {
        return;
    }
    m_resolvedPageAliases = std::move(next);
    if (!m_starting) {
        Q_EMIT pageAliasesChanged();
    }
}

void ModuleHost::rebuildShortcutReferences(bool emitSignal)
{
    // Hold shared_ptr references and snapshot provider lists so plugin code in
    // shortcutReferences() cannot invalidate our iteration if it re-enters.
    QList<std::shared_ptr<Module>> ordered;
    for (auto it = m_modules.cbegin(); it != m_modules.cend(); ++it) {
        const std::shared_ptr<Module>& module = it.value();
        if (module->nodeRegistered && module->installed && module->state != ModuleState::Failed) {
            ordered.append(module);
        }
    }
    std::sort(ordered.begin(), ordered.end(), [this](const auto& a, const auto& b) {
        const bool aPrimary = isPrimary(*a);
        const bool bPrimary = isPrimary(*b);
        if (aPrimary != bPrimary) {
            return aPrimary;
        }
        return moduleSortsBefore(*a, *b);
    });

    QList<ResolvedShortcut> next;
    for (const std::shared_ptr<Module>& module : std::as_const(ordered)) {
        QList<ShortcutReferenceEntry> entries = module->shortcutEntries;
        const QList<ModuleContext::ShortcutProviderRegistration> providers = module->shortcutProviders;
        for (const ModuleContext::ShortcutProviderRegistration& reg : providers) {
            if (reg.isObject && !reg.object) {
                continue;
            }
            const QList<ShortcutReferenceEntry> provided = reg.provider->shortcutReferences();
            for (const ShortcutReferenceEntry& item : provided) {
                if (!item.action.trimmed().isEmpty()) {
                    entries.append(item);
                }
            }
        }
        std::stable_sort(entries.begin(), entries.end(),
                         [](const ShortcutReferenceEntry& a, const ShortcutReferenceEntry& b) {
                             return a.order < b.order;
                         });
        for (ShortcutReferenceEntry& entry : entries) {
            if (entry.section.isEmpty()) {
                entry.section = module->metadata.name;
            }
            next.append(ResolvedShortcut{module->metadata.id, std::move(entry)});
        }
    }

    if (next == m_cachedShortcuts) {
        return;
    }
    m_cachedShortcuts = std::move(next);
    if (emitSignal && !m_starting) {
        Q_EMIT shortcutReferencesChanged();
    }
}

bool ModuleHost::moduleSortsBefore(const Module& a, const Module& b) const
{
    if (a.metadata.order != b.metadata.order) {
        return a.metadata.order < b.metadata.order;
    }
    const int byName = m_collator.compare(a.metadata.name, b.metadata.name);
    if (byName != 0) {
        return byName < 0;
    }
    return a.metadata.id < b.metadata.id;
}

bool ModuleHost::categorySortsBefore(const ModuleCategoryMetadata& a, const ModuleCategoryMetadata& b) const
{
    if (a.order != b.order) {
        return a.order < b.order;
    }
    const int byName = m_collator.compare(a.name, b.name);
    if (byName != 0) {
        return byName < 0;
    }
    return a.id < b.id;
}

std::optional<int> ModuleHost::pageOrder(const QString& pageId) const
{
    const std::shared_ptr<Module> module = m_modules.value(owningModule(pageId));
    if (!module || pageId == module->metadata.id) {
        return std::nullopt;
    }
    const ModulePageMetadata* const page = module->metadata.page(pageId.mid(module->metadata.id.size() + 1));
    return page ? page->order : std::nullopt;
}

qsizetype ModuleHost::orderedSlot(const QString& categoryNode, const Module& module, std::optional<int> order) const
{
    return siblingSlot(categoryNode, [this, &module, order](const QString& siblingId) {
        const std::shared_ptr<Module> other = m_modules.value(owningModule(siblingId));
        if (other && siblingId == other->metadata.id && other->nodeRegistered) {
            // A module node. At one value, it comes before a page.
            return order ? *order < other->metadata.order : moduleSortsBefore(module, *other);
        }
        const std::optional<int> siblingOrder = pageOrder(siblingId);
        if (!siblingOrder) {
            // A page with no place of its own, of a module or of the
            // application, comes after every entry that has one.
            return true;
        }
        if (!order) {
            return module.metadata.order <= *siblingOrder;
        }
        if (*order != *siblingOrder) {
            return *order < *siblingOrder;
        }
        // The pages of one module are placed in declaration order.
        return other.get() != &module && moduleSortsBefore(module, *other);
    });
}

qsizetype ModuleHost::siblingSlot(const QString& parentId,
                                  const std::function<bool(const QString& siblingId)>& sortsAfter) const
{
    const QList<PageRegistry::Entry> siblings = m_controller->registry()->childPages(parentId);
    for (qsizetype i = 0; i < siblings.size(); ++i) {
        if (sortsAfter(siblings.at(i).id)) {
            return i;
        }
    }
    return -1;
}

void ModuleHost::ensureCategoryNode(const QString& categoryId)
{
    if (m_registeredCategoryNodes.contains(categoryId)) {
        return;
    }
    const ModuleCategoryMetadata category = m_categories.value(categoryId);
    // Among the top-level entries, before the first category that sorts
    // after this one. The host application's own top-level pages are not
    // categories and keep their place.
    const qsizetype slot = siblingSlot(QString(), [this, &category](const QString& siblingId) {
        if (!siblingId.startsWith(CategoryPrefix)) {
            return false;
        }
        const auto other = m_categories.constFind(siblingId.mid(CategoryPrefix.size()));
        return other != m_categories.cend() && categorySortsBefore(category, *other);
    });
    PageRegistry::Entry entry;
    entry.id = categoryNodeId(categoryId);
    entry.title = category.name;
    entry.iconSource = category.icon;
    entry.isCollapsible = true;
    auto placeholder = std::make_unique<ModuleHostPlaceholderPage>(entry.id, this, QString(), QString(), nullptr);
    entry.controller = placeholder.get();
    if (!m_controller->registry()->registerPage(std::move(entry), slot)) {
        return;
    }
    // Parented to the ApplicationController, whose registry keeps pointing
    // at it for as long as it lives, even if this host goes first.
    placeholder.release()->setParent(m_controller.data());
    m_registeredCategoryNodes.insert(categoryId);
}

bool ModuleHost::registerPlaceholder(const QString& id, const QString& parentId, const QString& title,
                                     const QString& icon, const Module& module, const ModulePageMetadata* page,
                                     qsizetype pageSlot)
{
    PageRegistry::Entry entry;
    entry.id = id;
    entry.parentId = parentId;
    entry.title = title;
    entry.iconSource = icon;
    // A module node and a group have no QML: each shows while one of its
    // children does. Every other page shows ModulePage until its module loads.
    entry.qmlSource = page && !page->group ? placeholderPageUrl() : QUrl();
    // ModulePage, like the module page that replaces it, is created
    // with its context set (PageRegistry::Entry::passesContext).
    entry.passesContext = !entry.qmlSource.isEmpty();
    // Kept by bindPage, so the page the module binds stays collapsible too.
    entry.isCollapsible = page ? page->collapsible : true;
    if (page) {
        entry.visibility = page->visibility;
        entry.hasDividerAfter = page->dividerAfter;
        if (!page->counterpart.isEmpty()) {
            entry.counterpartId = page->counterpart.contains(QLatin1Char(':'))
                ? page->counterpart
                : pageId(module.metadata.id, page->counterpart);
        }
    }
    // Not tracked as a staging domain: it is never dirty. A group keeps it for
    // good, since no module page is ever bound to it.
    auto placeholder =
        std::make_unique<ModuleHostPlaceholderPage>(id, this, module.metadata.id, module.metadata.name, nullptr);
    entry.controller = placeholder.get();
    qsizetype slot = pageSlot;
    if (!page) {
        // A module node: before the first sibling module that sorts after
        // it. Under a category, pages placed in the category directly can
        // have a place among the modules. Under a module node, the other
        // entries are that module's own pages, which come before its nested
        // modules.
        if (parentId.startsWith(CategoryPrefix)) {
            slot = orderedSlot(parentId, module, std::nullopt);
        } else {
            slot = siblingSlot(parentId, [this, &module](const QString& siblingId) {
                const std::shared_ptr<Module> other = m_modules.value(siblingId);
                return other && other->nodeRegistered && other.get() != &module && moduleSortsBefore(module, *other);
            });
        }
    }
    if (!m_controller->registry()->registerPage(std::move(entry), slot)) {
        return false;
    }
    // Parented to the ApplicationController, so it lives until the
    // controller is destroyed, and is not deleted when bindPage replaces it.
    // The page built from it (ModulePage.qml) holds it as `controller`
    // until PageHost's Loader has torn that page down, which nothing here can
    // observe, and QML that kept a reference has no way to be told it went.
    // One per placeholder registered, so what it keeps is bounded by the
    // sidebar.
    placeholder.release()->setParent(m_controller.data());
    return true;
}

void ModuleHost::placeModules(QList<std::shared_ptr<Module>> modules)
{
    // Every page registered announces itself (pageRegistered), and a slot of
    // that can change the search query while a module has some of its pages
    // in the sidebar and not yet the others. The providers that query owes
    // load once the placing is over (loadOwedSearchProviders).
    const QScopedValueRollback placing(m_placingModules, true);
    PageRegistry* const registry = m_controller->registry();
    std::stable_sort(modules.begin(), modules.end(), [this](const auto& a, const auto& b) {
        return moduleSortsBefore(*a, *b);
    });

    // A module whose id is already a page id (one of the host application's
    // own pages) would take over that page in owningModule.
    // The same for its pages: binding into a page id the host already uses
    // would take that page over.
    for (auto it = modules.begin(); it != modules.end();) {
        const ModuleMetadata& metadata = (*it)->metadata;
        QString taken = registry->hasPage(metadata.id) ? metadata.id : QString();
        for (const ModulePageMetadata& page : metadata.pages) {
            if (taken.isEmpty() && registry->hasPage(pageId(metadata.id, page.id))) {
                taken = pageId(metadata.id, page.id);
            }
        }
        if (!taken.isEmpty()) {
            transition(**it, ModuleState::Failed,
                       QStringLiteral("%1 is already the id of another page in the sidebar").arg(taken), false);
            it = modules.erase(it);
        } else {
            ++it;
        }
    }
    QHash<QString, Module*> batch;
    for (const auto& module : std::as_const(modules)) {
        batch.insert(module->metadata.id, module.get());
    }

    // Nesting: a module goes under the module it names as its parent when
    // that module is placed already or is placed now; otherwise under its
    // category.
    // The primary module has no node, so it nests under nothing and nothing
    // nests under it.
    for (const auto& module : std::as_const(modules)) {
        const QString& parent = module->metadata.parent;
        module->nodeParent.clear();
        if (parent.isEmpty() || isPrimary(*module)) {
            continue;
        }
        if (parent == m_primaryModule) {
            qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << module->metadata.id << "nests under" << parent
                                           << "which has no node, since it is the primary module. It goes under its "
                                              "category.";
            continue;
        }
        const std::shared_ptr<Module> target = m_modules.value(parent);
        if (batch.contains(parent) || (target && target->nodeRegistered)) {
            module->nodeParent = parent;
        } else {
            qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << module->metadata.id << "nests under" << parent
                                           << "which is not available; it goes under its category";
        }
    }
    // Break nesting cycles, and only them. In each cycle, the member that
    // sorts first goes under its category, and the rest stay nested.
    {
        QHash<const Module*, int> rank;
        for (qsizetype i = 0; i < modules.size(); ++i) {
            rank.insert(modules.at(i).get(), int(i));
        }
        enum Mark {
            Unvisited,
            OnPath,
            Done
        };
        QHash<const Module*, Mark> mark;
        for (const auto& start : std::as_const(modules)) {
            QList<Module*> path;
            Module* cursor = start.get();
            while (cursor && mark.value(cursor, Unvisited) == Unvisited) {
                mark.insert(cursor, OnPath);
                path.append(cursor);
                cursor = batch.value(cursor->nodeParent, nullptr);
            }
            if (cursor && mark.value(cursor) == OnPath) {
                const QList<Module*> cycle = path.mid(path.indexOf(cursor));
                Module* const breaker = *std::min_element(cycle.cbegin(), cycle.cend(), [&rank](auto* a, auto* b) {
                    return rank.value(a) < rank.value(b);
                });
                qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << breaker->metadata.id
                                               << "is in a nesting cycle; it goes under its category";
                breaker->nodeParent.clear();
            }
            for (Module* visited : std::as_const(path)) {
                mark.insert(visited, Done);
            }
        }
    }

    // Categories: a module under a category uses it, and so does a page
    // placed in a category directly.
    struct ForeignRoot
    {
        Module* module;
        qsizetype pageIndex;
    };
    QList<ForeignRoot> foreignRoots;
    QHash<const Module*, QSet<QString>> foreignPages;
    QSet<QString> usedCategories;
    for (const auto& module : std::as_const(modules)) {
        module->category.clear();
        if (module->nodeParent.isEmpty() && !isPrimary(*module)) {
            QString category = module->metadata.category.isEmpty() ? DefaultCategory : module->metadata.category;
            if (!m_categories.contains(category)) {
                qCInfo(lcModuleHost).noquote()
                    << "ModuleHost: module" << module->metadata.id << "names unknown category" << category
                    << "- it goes under" << DefaultCategory;
                category = DefaultCategory;
            }
            module->category = category;
            usedCategories.insert(category);
        }
        // A page is foreign when it is placed outside its module: in a
        // category, or under another module's page. Its local descendants
        // go with it. The rest are registered under the module node.
        QSet<QString>& foreign = foreignPages[module.get()];
        const QList<ModulePageMetadata>& pages = module->metadata.pages;
        for (qsizetype i = 0; i < pages.size(); ++i) {
            const ModulePageMetadata& page = pages.at(i);
            const bool crossModule = page.parent.contains(QLatin1Char(':'));
            bool inCategory = !page.category.isEmpty();
            if (inCategory && !m_categories.contains(page.category)) {
                qCInfo(lcModuleHost).noquote()
                    << "ModuleHost: page" << pageId(module->metadata.id, page.id) << "names unknown category"
                    << page.category << "- it stays under its module";
                inCategory = false;
            }
            if (inCategory || crossModule) {
                foreign.insert(page.id);
                foreignRoots.append(ForeignRoot{module.get(), i});
                if (inCategory) {
                    usedCategories.insert(page.category);
                }
            } else if (!page.parent.isEmpty() && foreign.contains(page.parent)) {
                foreign.insert(page.id);
            }
        }
    }
    QList<ModuleCategoryMetadata> categories;
    for (const QString& id : std::as_const(usedCategories)) {
        categories.append(m_categories.value(id));
    }
    std::sort(categories.begin(), categories.end(), [this](const auto& a, const auto& b) {
        return categorySortsBefore(a, b);
    });
    for (const ModuleCategoryMetadata& category : std::as_const(categories)) {
        ensureCategoryNode(category.id);
    }

    // Module nodes and their own pages, pre-order: a module's node, its
    // pages in declaration order, then the modules nested under it. Every
    // parent therefore exists before its children, and siblings keep their
    // sort order.
    // A module whose node or one of whose pages could not be registered never
    // loads: binding it would bind into placeholders that are missing. The
    // modules nested under a node that is missing go with it.
    const std::function<void(Module&, const QString&)> failTree = [&](Module& module, const QString& reason) {
        transition(module, ModuleState::Failed, reason, false);
        for (const auto& child : std::as_const(modules)) {
            if (child->nodeParent == module.metadata.id && !child->nodeRegistered) {
                failTree(*child, QStringLiteral("its parent module %1 could not be placed").arg(module.metadata.id));
            }
        }
    };
    const std::function<void(Module&)> placeTree = [&](Module& module) {
        // The primary module has no node, and its root pages go to the top
        // level. Placed counts as its node being up (nodeRegistered).
        if (!isPrimary(module)) {
            const QString parent = module.nodeParent.isEmpty() ? categoryNodeId(module.category) : module.nodeParent;
            if (!registerPlaceholder(module.metadata.id, parent, module.metadata.name, module.metadata.icon, module,
                                     nullptr)) {
                failTree(module, QStringLiteral("its node could not take its place in the sidebar"));
                return;
            }
        }
        module.nodeRegistered = true;
        const QSet<QString>& foreign = foreignPages.value(&module);
        for (const ModulePageMetadata& page : std::as_const(module.metadata.pages)) {
            if (foreign.contains(page.id)) {
                continue;
            }
            const QString pageParent =
                page.parent.isEmpty() ? moduleRoot(module) : pageId(module.metadata.id, page.parent);
            // The primary module's root pages go before the category nodes,
            // each after the ones placed before it.
            const qsizetype slot = pageParent.isEmpty() ? primaryPageSlot() : -1;
            if (!registerPlaceholder(pageId(module.metadata.id, page.id), pageParent, page.name, page.icon, module,
                                     &page, slot)) {
                transition(module, ModuleState::Failed, PageNotPlaced, false);
            }
        }
        for (const auto& child : std::as_const(modules)) {
            if (child->nodeParent == module.metadata.id) {
                placeTree(*child);
            }
        }
    };
    for (const auto& module : std::as_const(modules)) {
        if (!batch.contains(module->nodeParent)) {
            placeTree(*module);
        }
    }

    // Pages placed outside their module, now that every module's own pages
    // exist. A page under another module's page waits for that page when it
    // is itself placed outside its module, so the order modules were found
    // in does not decide where a page lands. A target that never appears
    // (its module is not installed, failed, or does not declare it) leaves
    // the page under its own module.
    // The scoped ids of foreign pages already tried, placed or not, so a page
    // waiting on one of them stops waiting once it has been tried.
    QSet<QString> attempted;
    // The index in @p waiting of the page to break a cycle at, when every
    // page there waits on the page of another there: the first, in sort
    // order, of the pages on the cycle that following those waits from the
    // first page runs into. A page that only waits on the cycle is never the
    // one cut loose.
    const auto cycleBreaker = [](const QList<ForeignRoot>& waiting) -> qsizetype {
        // Each page waited on, by scoped id, to the root whose subtree
        // holds it: the root, and its local descendants that follow it.
        QHash<QString, qsizetype> holder;
        for (qsizetype i = 0; i < waiting.size(); ++i) {
            const ForeignRoot& root = waiting.at(i);
            const QList<ModulePageMetadata>& pages = root.module->metadata.pages;
            QSet<QString> subtree{pages.at(root.pageIndex).id};
            holder.insert(pageId(root.module->metadata.id, pages.at(root.pageIndex).id), i);
            for (qsizetype p = root.pageIndex + 1; p < pages.size() && subtree.contains(pages.at(p).parent); ++p) {
                subtree.insert(pages.at(p).id);
                holder.insert(pageId(root.module->metadata.id, pages.at(p).id), i);
            }
        }
        QList<qsizetype> path;
        qsizetype at = 0;
        while (!path.contains(at)) {
            path.append(at);
            const ForeignRoot& root = waiting.at(at);
            const qsizetype next = holder.value(root.module->metadata.pages.at(root.pageIndex).parent, -1);
            if (next < 0) {
                // Unreachable while every page waits on one held here.
                return at;
            }
            at = next;
        }
        const QList<qsizetype> cycle = path.mid(path.indexOf(at));
        return *std::min_element(cycle.cbegin(), cycle.cend());
    };
    const auto placeForeign = [&](const ForeignRoot& root, const QString& parent) {
        Module& module = *root.module;
        const QList<ModulePageMetadata>& pages = module.metadata.pages;
        const ModulePageMetadata& rootPage = pages.at(root.pageIndex);
        // A page that falls back under its own module goes after the
        // module's other pages and before the modules nested under it, like
        // the module's own pages. For the primary module that is the top
        // level, before the category nodes.
        qsizetype slot = -1;
        if (isPrimary(module) && parent.isEmpty()) {
            slot = primaryPageSlot();
        } else if (parent == module.metadata.id) {
            slot = siblingSlot(parent, [this](const QString& siblingId) {
                const std::shared_ptr<Module> other = m_modules.value(siblingId);
                return other && other->nodeRegistered;
            });
        } else if (rootPage.order && parent.startsWith(CategoryPrefix)) {
            slot = orderedSlot(parent, module, rootPage.order);
        } else {
            // Anywhere else it goes before the first page another module
            // placed there from outside itself whose module sorts after this
            // one. Everything else there comes first: module nodes, the
            // target page's own child pages, the application's pages, and in
            // a category the pages that have an `Order`. Only the page of a
            // refused module comes after it. A start places these pages in
            // module order, each after those already there, and the refused
            // modules last, so this puts a page of a module that arrives
            // while the app runs where a restart would.
            const QString parentOwner = owningModule(parent);
            slot = siblingSlot(parent, [this, &module, &parentOwner](const QString& siblingId) {
                if (siblingId.startsWith(RefusedPrefix)) {
                    return true;
                }
                const QString siblingOwner = owningModule(siblingId);
                const std::shared_ptr<Module> other = m_modules.value(siblingOwner);
                if (!other || other.get() == &module || siblingId == siblingOwner || siblingOwner == parentOwner
                    || pageOrder(siblingId)) {
                    return false;
                }
                return moduleSortsBefore(module, *other);
            });
        }
        attempted.insert(pageId(module.metadata.id, rootPage.id));
        bool placed = registerPlaceholder(pageId(module.metadata.id, rootPage.id), parent, rootPage.name, rootPage.icon,
                                          module, &rootPage, slot);
        // The root's local descendants follow it in the pre-ordered list.
        QSet<QString> subtree{rootPage.id};
        for (qsizetype i = root.pageIndex + 1; i < pages.size(); ++i) {
            const ModulePageMetadata& page = pages.at(i);
            if (!subtree.contains(page.parent)) {
                break;
            }
            subtree.insert(page.id);
            attempted.insert(pageId(module.metadata.id, page.id));
            placed = registerPlaceholder(pageId(module.metadata.id, page.id), pageId(module.metadata.id, page.parent),
                                         page.name, page.icon, module, &page)
                && placed;
        }
        if (!placed) {
            transition(module, ModuleState::Failed, PageNotPlaced, false);
        }
    };
    QList<ForeignRoot> pending;
    for (const ForeignRoot& root : std::as_const(foreignRoots)) {
        if (root.module->nodeRegistered) {
            pending.append(root);
        }
    }
    while (!pending.isEmpty()) {
        QList<ForeignRoot> waiting;
        for (const ForeignRoot& root : std::as_const(pending)) {
            const ModulePageMetadata& page = root.module->metadata.pages.at(root.pageIndex);
            const QString scoped = pageId(root.module->metadata.id, page.id);
            if (page.parent.isEmpty()) {
                placeForeign(root, categoryNodeId(page.category));
                continue;
            }
            if (registry->hasPage(page.parent)) {
                placeForeign(root, page.parent);
                continue;
            }
            const qsizetype colon = page.parent.indexOf(QLatin1Char(':'));
            const QString targetModuleId = page.parent.left(colon);
            const QString targetPage = page.parent.mid(colon + 1);
            Module* const target = batch.value(targetModuleId, nullptr);
            // Worth waiting for only while the target page is one placed
            // outside its own module and not tried yet. A page of the
            // target's own that is missing failed to register already.
            if (target && target->nodeRegistered && foreignPages.value(target).contains(targetPage)
                && !attempted.contains(page.parent)) {
                waiting.append(root);
                continue;
            }
            qCInfo(lcModuleHost).noquote() << "ModuleHost: page" << scoped << "goes under" << page.parent
                                           << "which is not available; it stays under its module";
            placeForeign(root, moduleRoot(*root.module));
        }
        if (waiting.size() == pending.size()) {
            // Nothing was placed, so every page left waits on a page of
            // another that waits too, and following those waits goes round
            // a cycle. The page that sorts first in that cycle stays under
            // its module, and the next round places the rest of the cycle,
            // and the pages that wait on it from outside, under their
            // targets.
            const qsizetype breaker = cycleBreaker(waiting);
            const ForeignRoot root = waiting.takeAt(breaker);
            const ModulePageMetadata& page = root.module->metadata.pages.at(root.pageIndex);
            qCInfo(lcModuleHost).noquote()
                << "ModuleHost: page" << pageId(root.module->metadata.id, page.id) << "goes under" << page.parent
                << "in a cycle of pages placed under each other; it stays under its module";
            placeForeign(root, moduleRoot(*root.module));
        }
        pending = waiting;
    }
}

void ModuleHost::validateCounterpartsOf(const QList<std::shared_ptr<Module>>& modules) const
{
    QSet<QString> placed;
    for (const std::shared_ptr<Module>& module : modules) {
        if (module->nodeRegistered) {
            placed.insert(module->metadata.id);
        }
    }
    if (placed.isEmpty()) {
        return;
    }
    // Their pages that name a counterpart, and every page already in the
    // sidebar that names one of theirs: an application that checks its own
    // pages (PageRegistry::validateCounterparts) before start() cannot have
    // seen such a counterpart resolve. The rest are left alone, so a module
    // that arrives while the app runs does not warn about the application's
    // pages again.
    PageRegistry* const registry = m_controller->registry();
    QStringList ids;
    for (const PageRegistry::Entry& entry : registry->allPagesRef()) {
        if (!entry.counterpartId.isEmpty()
            && (placed.contains(owningModule(entry.id)) || placed.contains(owningModule(entry.counterpartId)))) {
            ids.append(entry.id);
        }
    }
    registry->validateCounterparts(ids);
}

QString ModuleHost::owningModule(const QString& pageId) const
{
    if (pageId.startsWith(CategoryPrefix) || pageId.startsWith(RefusedPrefix)) {
        return QString();
    }
    // The module's node, or one of the pages its metadata declares. A host
    // page that merely starts with `<module>:` is not the module's, and
    // opening it must not load the module.
    const qsizetype colon = pageId.indexOf(QLatin1Char(':'));
    const QString candidate = colon > 0 ? pageId.left(colon) : pageId;
    const std::shared_ptr<Module> module = m_modules.value(candidate);
    if (!module) {
        return QString();
    }
    if (colon > 0 && !module->metadata.page(pageId.mid(colon + 1))) {
        return QString();
    }
    return candidate;
}

bool ModuleHost::navigatedElsewhere(const QString& landing, quint64 navigations, const QString& pageId) const
{
    // Away and back to the page being left still counts: the controller drops
    // the outer navigation either way.
    const QString now = m_controller->currentPageId();
    return now != pageId && (now != landing || m_navigations != navigations);
}

void ModuleHost::onNavigation(const QString& pageId)
{
    // The hook runs before the controller moves, so the current page is still
    // the one being left. A slot reacting to a load that navigates elsewhere
    // on its own moves it, and that newer navigation wins: nothing more is
    // loaded for this one. One that lands on this same page lets it go on.
    const QString landing = m_controller->currentPageId();
    const quint64 navigations = ++m_navigations;
    if (m_placingModules || m_preparingModules) {
        // A slot of a page taking its place in the sidebar (pageRegistered)
        // or of the prepare phase navigated. Defer the load until placing and
        // prepare finish.
        m_navigationOwed = owningModule(pageId);
        return;
    }
    // This newer navigation wins over one still owed.
    m_navigationOwed.reset();
    openPage(pageId, landing, navigations);
}

void ModuleHost::openPage(const QString& pageId, const QString& landing, quint64 navigations)
{
    // Loads below finish their own pages through this navigation, not on
    // their own (showSectionsOn).
    const QString outerOpening = std::exchange(m_openingPage, pageId);
    const auto restore = qScopeGuard([this, &outerOpening] {
        m_openingPage = outerOpening;
    });
    // The page's own module, then every module that adds a section to it, so
    // the page shows complete on its first paint.
    const QString owner = owningModule(pageId);
    if (const std::shared_ptr<Module> module = m_modules.value(owner);
        module && module->state == ModuleState::Available && !m_loadingModule.isEmpty()) {
        // Reached from inside a load, for example when the mode gate moves
        // off a page that the loading module omits. canLoadNow refuses every
        // load now. The load that runs binds the pages of its own module. The
        // page of another module is owed instead, and the end of the load
        // pays it (loadOwedNavigation). loadExtenders notes its extenders as
        // owed too.
        if (owner != m_loadingModule) {
            m_navigationOwed = owner;
        }
    } else if (module && module->state == ModuleState::Available) {
        QString error;
        if (!loadModule(owner, &error)) {
            // The placeholder page says why and offers a retry.
            qCWarning(lcModuleHost).noquote()
                << "ModuleHost: opening" << pageId << "could not load module" << owner << "-" << error;
        }
        if (navigatedElsewhere(landing, navigations, pageId)) {
            return;
        }
    }
    loadExtenders(pageId, landing, navigations);
}

void ModuleHost::loadOwedNavigation()
{
    // A placing nested in another (a slot that rescanned) leaves the debt to
    // the outer one, whose pages are not all in the sidebar yet.
    if (!m_navigationOwed || m_placingModules || m_preparingModules || !m_controller) {
        return;
    }
    const QString owner = *std::exchange(m_navigationOwed, std::nullopt);
    // Only while the page that navigation opened, or another page of the
    // same module, is still on screen. The controller may have refused to
    // move there.
    const QString shown = m_controller->currentPageId();
    if (owningModule(shown) != owner) {
        return;
    }
    openPage(shown, shown, m_navigations);
}

void ModuleHost::loadExtenders(const QString& pageId, const QString& landing, quint64 navigations)
{
    // The sections they would add are shown by whoever answers
    // extensionsFor, and that is not this host, so their code would run for
    // nothing.
    if (!m_holdsExtensionProvider) {
        return;
    }
    // While a module loads, or modules take their place, canLoadNow refuses
    // every load, so nothing can be loaded for the page now. It is owed
    // instead, and the load that is running, or addModule once the placing
    // is over, pays it (loadOwedExtenders).
    if (!m_loadingModule.isEmpty() || m_placingModules || m_preparingModules) {
        m_extendersOwed = true;
        return;
    }
    // A page whose own module did not load shows its placeholder, which has
    // no slots, so running the extenders' code would show nothing.
    const QString owner = owningModule(pageId);
    if (const std::shared_ptr<Module> module = m_modules.value(owner);
        !owner.isEmpty() && (!module || module->state != ModuleState::Loaded)) {
        return;
    }
    QStringList toLoad;
    const QList<ActiveExtension> extensions = m_extensionsByPage.value(pageId);
    for (const ActiveExtension& extension : extensions) {
        if (!toLoad.contains(extension.moduleId)) {
            toLoad.append(extension.moduleId);
        }
    }
    for (const QString& moduleId : std::as_const(toLoad)) {
        const std::shared_ptr<Module> module = m_modules.value(moduleId);
        if (!module || module->state != ModuleState::Available) {
            // A section of a module that did not load shows its error.
            continue;
        }
        if (!m_catalog->plugin(moduleId)) {
            // Withdrawn in the scan being announced: its pluginRemoved is
            // still on its way, and loading it now could only fail.
            continue;
        }
        QString error;
        if (!loadModule(moduleId, &error)) {
            qCWarning(lcModuleHost).noquote()
                << "ModuleHost: opening" << pageId << "could not load module" << moduleId << "-" << error;
        }
        if (navigatedElsewhere(landing, navigations, pageId)) {
            return;
        }
    }
}

void ModuleHost::loadOwedExtenders()
{
    // Every load comes through here once its outcome is settled, whatever
    // started it, and so does every module once it has taken its place
    // (addModule). A page that a slot opened meanwhile, or whose extensions
    // changed then, could load nothing (loadExtenders). The page
    // on screen now gets what extends it, as opening it would have given
    // it. A page whose own module was refused gets nothing: loadExtenders
    // skips it, and its placeholder offers to load the module
    // (ModuleHostPlaceholderPage::canRetry). The loads made here come through
    // here in turn, so a page one of their slots opens is paid the same way.
    if (!m_extendersOwed || !m_controller) {
        return;
    }
    m_extendersOwed = false;
    const QString shown = m_controller->currentPageId();
    loadExtenders(shown, shown, m_navigations);
}

void ModuleHost::showSectionsOn(const Module& owner)
{
    // Every step below is about sections a ExtensionSlot shows, and no ExtensionSlot
    // shows this host's.
    if (!m_holdsExtensionProvider) {
        return;
    }
    // Collected first, so no slot runs while the maps are being walked. Only
    // pages with a section to list: one from a module that is not Available
    // (extensionsFor skips those, and each is announced when its module
    // loads, by transition()).
    QStringList pages;
    for (auto it = m_extensionsByPage.cbegin(); it != m_extensionsByPage.cend(); ++it) {
        if (owningModule(it.key()) != owner.metadata.id) {
            continue;
        }
        const bool listsSomething = std::any_of(it->cbegin(), it->cend(), [this](const ActiveExtension& extension) {
            const std::shared_ptr<Module> module = m_modules.value(extension.moduleId);
            return module && module->state != ModuleState::Available;
        });
        if (listsSomething) {
            pages.append(it.key());
        }
    }
    const QList<std::shared_ptr<Module>> modules = m_modules.values();
    for (const std::shared_ptr<Module>& other : modules) {
        if (other.get() != &owner && other->state == ModuleState::Loaded) {
            attachExtensions(*other);
        }
    }
    for (const QString& page : std::as_const(pages)) {
        m_controller->notifyExtensionsChanged(page);
    }
    // A retry on the open page: load what extends it, as opening it would
    // have. A navigation in progress does that itself, once it is done.
    if (m_holdsNavigationHook && m_openingPage.isEmpty()) {
        const QString current = m_controller->currentPageId();
        if (owningModule(current) == owner.metadata.id) {
            loadExtenders(current, current, m_navigations);
        }
    }
}

bool ModuleHost::canLoadNow(const QString& moduleId, QString* errorString, bool allowDuringPrepare) const
{
    const auto fail = [errorString](const QString& message) {
        if (errorString) {
            *errorString = message;
        }
        return false;
    };
    if (!m_controller) {
        return fail(QStringLiteral("the ApplicationController is gone"));
    }
    // Every registration below is refused off the controller's thread, which
    // would leave a module marked loaded with nothing bound.
    if (QThread::currentThread() != m_controller->thread()) {
        return fail(QStringLiteral("module %1 can only be loaded on the GUI thread").arg(moduleId));
    }
    if (!m_loadingModule.isEmpty()) {
        // Reached from inside another module's load (a slot that navigated).
        // Running this one now would overwrite the load record of the one
        // still in registerInto, or run registerInto twice for the same
        // module.
        return fail(QStringLiteral("module %1 is still loading").arg(m_loadingModule));
    }
    if (m_placingModules) {
        // Reached from a slot of a page taking its place (pageRegistered).
        // A module loaded now would bind into a sidebar that does not have
        // all of its pages yet, and a module that arrived turned off after a
        // crash has not been disabled yet.
        return fail(QStringLiteral("modules are still taking their place in the sidebar"));
    }
    if (m_preparingModules && !allowDuringPrepare) {
        return fail(QStringLiteral("modules are still running their prepare phase"));
    }
    return true;
}

bool ModuleHost::loadModule(const QString& moduleId, QString* errorString)
{
    const auto fail = [errorString](const QString& message) {
        if (errorString) {
            *errorString = message;
        }
        return false;
    };
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return fail(QStringLiteral("no module %1").arg(moduleId));
    }
    switch (module->state) {
    case ModuleState::Loaded:
        return true;
    case ModuleState::Failed:
    case ModuleState::DisabledAfterCrash:
        return fail(module->reason);
    case ModuleState::Available:
        break;
    }
    if (!canLoadNow(moduleId, errorString)) {
        return false;
    }
    // Turned off after a crash and still Available: the caller is a slot
    // that runs once its pages are placed but before addModule has disabled
    // it (a search results update, say). A retry turns it on before it gets
    // here (retryModule). It is disabled now rather than loaded, which would
    // run the code that crashed without the user asking.
    if (m_loadRecord->isDisabled(moduleId)) {
        disableAfterCrash(*module);
        // A slot of that may have retried it, which loads it.
        return module->state == ModuleState::Loaded || fail(module->reason);
    }
    // Not on offer: withdrawn in the scan being announced, whose
    // pluginRemoved for it is still on its way (a slot of that scan's earlier
    // announcements asked for it). It fails as the removal does, so that
    // removal, when it comes, finds it so and announces nothing more.
    if (!m_catalog->plugin(moduleId)) {
        withdrawModule(*module);
        return fail(FileRemoved);
    }
    // Held until the module's state is settled, so a slot reached while its
    // code runs or its pages bind (pageBound, a navigation) cannot run its
    // registerInto again. Released just before the transition that announces
    // the outcome, so a slot of that may load the next module.
    m_loadingModule = moduleId;
    const bool recorded = m_loadRecord->recordLoading(moduleId);
    const auto finishLoading = [this, recorded]() {
        m_loadRecord->clearLoading(m_loadingModule, recorded);
        m_loadingModule.clear();
    };
    // The way out of a failed load. Its transition comes first, then what
    // the load kept other pages from loading (loadOwedNavigation and
    // loadOwedExtenders), then the
    // search providers a query asked for meanwhile. A slot of the failure
    // transition, or of those loads, may have retried the module and loaded
    // it, which is then the outcome to report. A module the catalog stopped
    // offering while its code ran, which onPluginRemoved leaves to the load,
    // is withdrawn as that removal would have done: its extensions go
    // inactive and it fails for its removal, announced once, rather than for
    // the load's reason with its sections still on other pages.
    const auto failLoad = [this, &module, &moduleId, &fail, &finishLoading](const QString& reason, bool retryable) {
        finishLoading();
        const bool withdrawn = !m_catalog->plugin(moduleId);
        if (withdrawn) {
            // The module fails for its removal, so a load that failed for
            // another reason says that reason here, or it would go unheard.
            if (reason != FileRemoved) {
                qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << moduleId
                                               << "was removed while it loaded, and its load failed too:" << reason;
            }
            withdrawModule(*module);
        } else {
            transition(*module, ModuleState::Failed, reason, retryable);
        }
        loadOwedNavigation();
        loadOwedExtenders();
        if (m_searchProvidersOwed) {
            loadOwedSearchProviders();
        }
        return module->state == ModuleState::Loaded || fail(withdrawn ? FileRemoved : reason);
    };

    QString loadError;
    QObject* const root = m_catalog->load(moduleId, &loadError);
    if (!root) {
        // A library that did not load may load another time, once what it
        // needs is installed. One that is mapped already failed because the
        // root object it handed out was deleted since, and loading it again
        // hands out the same deleted object.
        return failLoad(loadError, !m_catalog->isLoaded(moduleId));
    }
    auto* const controlModule = qobject_cast<IControlModule*>(root);
    if (!controlModule) {
        return failLoad(QStringLiteral("its root object does not implement IControlModule"), false);
    }
    // The placeholders were built from the metadata read at start(). Code
    // loaded from a file that changed since then expects other pages, and
    // binding it would half-match them. PluginCatalog::load offers what it
    // has just loaded, so the plugin is on offer here. Were it not, it fails
    // as its removal does (failLoad), which then announces nothing more.
    const std::optional<PhosphorRegistry::PluginMetadata> offered = m_catalog->plugin(moduleId);
    if (!offered || offered->metaData != module->rawMetadata) {
        return failLoad(offered ? MetadataChanged : FileRemoved, false);
    }

    // If this module has not yet completed prepare() (for example after a
    // retry or for a module implementing IControlModulePrepare without eager
    // `"Prepare": true`), run prepare() right before registerInto() under the
    // same crash sentinel, and commit its registrations atomically with
    // registerInto() only once both pass validation.
    std::unique_ptr<ModulePrepareContext> inlinePrepare;
    if (!module->prepared) {
        auto* const preparable = qobject_cast<IControlModulePrepare*>(root);
        if (module->metadata.prepare && !preparable) {
            return failLoad(
                QStringLiteral("its metadata says \"Prepare\": true, but its root object does not implement "
                               "IControlModulePrepare"),
                false);
        }
        if (preparable) {
            inlinePrepare.reset(new ModulePrepareContext(this, module->metadata));
            preparable->prepare(*inlinePrepare);
            const QStringList prepErrors = validatePrepareContext(*inlinePrepare);
            if (!prepErrors.isEmpty()) {
                return failLoad(prepErrors.join(QStringLiteral("; ")), true);
            }
        }
    }

    ModuleContext context(this, module->metadata, inlinePrepare ? &inlinePrepare->m_configFiles : nullptr);
    controlModule->registerInto(context);

    // Check the whole registration before anything takes effect. The load
    // record still names the module, for the search providers asked below.
    QStringList errors = context.m_errors;
    // The pages it omitted, with their local descendants. The pages are in
    // pre-order, so a page's local parent comes before it.
    QSet<QString> omitted;
    QStringList omittedPages;
    for (const ModulePageMetadata& page : std::as_const(module->metadata.pages)) {
        if (context.m_omittedPages.contains(page.id) || omitted.contains(page.parent)) {
            omitted.insert(page.id);
            omittedPages.append(pageId(moduleId, page.id));
        }
    }
    for (const ModulePageMetadata& page : std::as_const(module->metadata.pages)) {
        // A group has no page of the module's, and an omitted page is not
        // in this host.
        if (omitted.contains(page.id)) {
            if (context.m_registeredPages.contains(page.id)) {
                errors.append(QStringLiteral("registered page %1, which it omits").arg(page.id));
            }
        } else if (!page.group && !context.m_registeredPages.contains(page.id)) {
            errors.append(QStringLiteral("did not register page %1").arg(page.id));
        }
    }
    // An attachment to a page omitted after it was made.
    for (const ModuleContext::DomainAttachment& attachment : std::as_const(context.m_attachments)) {
        if (omitted.contains(attachment.localPageId)) {
            errors.append(QStringLiteral("attached a domain to page %1, which it omits").arg(attachment.localPageId));
        }
    }
    // A page toggle on a page omitted after it was set, or under an omitted
    // page. It would have no row to show on.
    for (const ModuleContext::ToggleRegistration& toggle : std::as_const(context.m_toggles)) {
        if (omitted.contains(toggle.localPageId)) {
            errors.append(QStringLiteral("set a page toggle on page %1, which it omits").arg(toggle.localPageId));
        } else if (!toggle.toggle) {
            errors.append(QStringLiteral("page %1's toggle was deleted during registration").arg(toggle.localPageId));
        }
    }
    for (const QPointer<Notice>& notice : std::as_const(context.m_notices)) {
        if (!notice) {
            errors.append(QStringLiteral("a notice was deleted during registration"));
        }
    }
    if (context.m_hasUnsavedChangesMessage && !context.m_unsavedChangesMessage) {
        errors.append(QStringLiteral("the unsaved changes message was deleted during registration"));
    }
    if (context.m_sidebarHeader && context.m_sidebarHeader->hasObject && !context.m_sidebarHeader->object) {
        errors.append(QStringLiteral("the sidebar header's object was deleted during registration"));
    }
    for (const ModuleExtensionMetadata& extension : std::as_const(module->metadata.extensions)) {
        if (!context.m_registeredExtensions.contains(extension.id)) {
            errors.append(QStringLiteral("did not register extension %1").arg(extension.id));
        }
    }
    QSet<const PageController*> liveControllers;
    for (const PageRegistry::Entry& entry : m_controller->registry()->allPagesRef()) {
        if (entry.controller) {
            liveControllers.insert(entry.controller.data());
        }
    }
    for (const auto& page : std::as_const(context.m_pages)) {
        if (!page.controller) {
            errors.append(QStringLiteral("page %1's controller was deleted during registration").arg(page.localId));
        } else if (liveControllers.contains(page.controller.data())) {
            errors.append(QStringLiteral("page %1's controller is already another page's").arg(page.localId));
        }
    }
    for (const QPointer<StagingDomain>& domain : std::as_const(context.m_domains)) {
        if (!domain) {
            errors.append(QStringLiteral("a domain was deleted during registration"));
        } else if (m_controller->isTrackedDomain(domain.data())) {
            errors.append(QStringLiteral("registered a domain the application already tracks"));
        }
    }
    for (const ModuleContext::SearchProviderRegistration& provider : std::as_const(context.m_searchProviders)) {
        if (provider.isObject && !provider.object) {
            errors.append(QStringLiteral("a search provider was deleted during registration"));
        }
        if (provider.hasNotifier && !provider.notifier) {
            errors.append(QStringLiteral("a search provider's notifier was deleted during registration"));
        }
    }
    for (const ModuleContext::HeaderControlRegistration& control : std::as_const(context.m_headerControls)) {
        if (control.hasObject && !control.object) {
            errors.append(QStringLiteral("a header control's object was deleted during registration"));
        }
    }
    for (const auto& aliasPair : std::as_const(context.m_pageAliases)) {
        const bool alreadyRegistered =
            std::any_of(module->runtimePageAliases.cbegin(), module->runtimePageAliases.cend(),
                        [&aliasPair](const auto& existing) {
                            return existing.first == aliasPair.first;
                        })
            || (inlinePrepare && inlinePrepare->m_registeredAliases.contains(aliasPair.first));
        if (alreadyRegistered) {
            errors.append(QStringLiteral("registered page alias %1 twice").arg(aliasPair.first));
        }
    }
    for (const ModuleContext::ShortcutProviderRegistration& provider : std::as_const(context.m_shortcutProviders)) {
        if (provider.isObject && !provider.object) {
            errors.append(QStringLiteral("a shortcut reference provider was deleted during registration"));
        }
        const bool alreadyRegistered =
            std::any_of(module->shortcutProviders.cbegin(), module->shortcutProviders.cend(),
                        [&provider](const ModuleContext::ShortcutProviderRegistration& existing) {
                            return existing.provider == provider.provider;
                        })
            || (inlinePrepare
                && std::any_of(inlinePrepare->m_shortcutProviders.cbegin(), inlinePrepare->m_shortcutProviders.cend(),
                               [&provider](const ModuleContext::ShortcutProviderRegistration& existing) {
                                   return existing.provider == provider.provider;
                               }));
        if (alreadyRegistered) {
            errors.append(QStringLiteral("registered a shortcut reference provider twice"));
        }
    }
    for (const ModuleContext::ShortcutTableProviderRegistration& provider :
         std::as_const(context.m_shortcutTableProviders)) {
        if (provider.isObject && !provider.object) {
            errors.append(QStringLiteral("a shortcut table provider was deleted during registration"));
        }
        if (provider.hasNotifier && !provider.notifier) {
            errors.append(QStringLiteral("a shortcut table provider's notifier was deleted during registration"));
        }
        const bool alreadyRegistered =
            std::any_of(module->shortcutTableProviders.cbegin(), module->shortcutTableProviders.cend(),
                        [&provider](const ModuleContext::ShortcutTableProviderRegistration& existing) {
                            return existing.provider == provider.provider;
                        })
            || (inlinePrepare
                && std::any_of(inlinePrepare->m_shortcutTableProviders.cbegin(),
                               inlinePrepare->m_shortcutTableProviders.cend(),
                               [&provider](const ModuleContext::ShortcutTableProviderRegistration& existing) {
                                   return existing.provider == provider.provider;
                               }));
        if (alreadyRegistered) {
            errors.append(QStringLiteral("registered a shortcut table provider twice"));
        }
    }
    for (const ConfigFileEntry& fileEntry : std::as_const(context.m_configFiles)) {
        const bool alreadyRegistered =
            std::any_of(module->configFiles.cbegin(), module->configFiles.cend(),
                        [&fileEntry](const ConfigFileEntry& existing) {
                            return existing.ownerId == fileEntry.ownerId && existing.filePath == fileEntry.filePath;
                        })
            || (inlinePrepare
                && std::any_of(inlinePrepare->m_configFiles.cbegin(), inlinePrepare->m_configFiles.cend(),
                               [&fileEntry](const ConfigFileEntry& existing) {
                                   return existing.ownerId == fileEntry.ownerId
                                       && existing.filePath == fileEntry.filePath;
                               }));
        if (alreadyRegistered) {
            errors.append(QStringLiteral("registered config file %1 twice").arg(fileEntry.filePath));
        }
    }
    if (context.m_releaseNotes.has_value()
        && (module->releaseNotes.has_value() || (inlinePrepare && inlinePrepare->m_releaseNotes.has_value()))) {
        errors.append(QStringLiteral("registered release notes twice"));
    }
    if (!errors.isEmpty()) {
        return failLoad(errors.join(QStringLiteral("; ")), true);
    }
    // context.m_domains holds the extensions' domains too, for the checks
    // above. The headless ones are told apart now, while the checks have
    // just found every one alive: module code run from here on can delete
    // one, and a deleted one could no longer be told from a section's.
    QSet<const StagingDomain*> extensionDomains;
    for (const auto& extension : std::as_const(context.m_extensions)) {
        extensionDomains.insert(extension.domain.data());
    }
    QList<QPointer<StagingDomain>> headless;
    for (const QPointer<StagingDomain>& domain : std::as_const(context.m_domains)) {
        if (!extensionDomains.contains(domain.data())) {
            headless.append(domain);
        }
    }
    // Each search provider is asked for its entries once now, while the load
    // record names the module, so one that crashes the first time it is asked
    // disables the module at the next start, as a crash in registerInto does.
    // Its later answers are not covered. Without a search controller nothing
    // ever asks.
    if (m_search) {
        for (const ModuleContext::SearchProviderRegistration& provider : std::as_const(context.m_searchProviders)) {
            // One asked before it can delete another.
            if (!provider.isObject || provider.object) {
                provider.provider->searchEntries();
            }
        }
    }
    if (inlinePrepare) {
        probePrepareShortcutProviders(*inlinePrepare);
    }
    probeContextShortcutProviders(context);
    m_loadRecord->clearLoading(m_loadingModule, recorded);

    CommittedPrepare prepared;
    bool preparedNow = false;
    if (inlinePrepare) {
        module->prepared = true;
        preparedNow = true;
        prepared = commitPrepareContext(*module, *inlinePrepare);
    }

    // From here on module code can run (a search provider asked above, an
    // isDirty override while a domain registers, a dirtyChanged or pageBound
    // slot), so a domain or controller the checks above found alive can be
    // gone by the time it is used. Each use checks again.
    //
    // The headless domains join Apply now. The extensions' domains join only
    // once their section is shown (attachExtensions), so a section that is
    // never shown never marks the application dirty. A headless domain that
    // is gone by now, or that the application refused, keeps its place as a
    // null entry, so moduleDomains() shows it went.
    for (const QPointer<StagingDomain>& domain : std::as_const(headless)) {
        if (domain && m_controller->registerDomain(domain.data())) {
            module->domains.append(domain);
        } else {
            module->domains.append(QPointer<StagingDomain>());
        }
    }
    for (const auto& extension : std::as_const(context.m_extensions)) {
        // Recorded even when its domain is gone, so the section shows that
        // error (extensionsFor) instead of vanishing.
        module->extensions.insert(extension.localId, Module::Extension{extension.domain, extension.qmlSource});
        if (!extension.domain) {
            continue;
        }
        // Adopted now, like a registered domain, since one that stays
        // inactive is never registered.
        if (!extension.domain->parent()) {
            extension.domain->setParent(m_controller);
        }
        // A section whose domain goes shows an error instead, which its page
        // has to be told about.
        connect(
            extension.domain.data(), &QObject::destroyed, this,
            [this, moduleId]() {
                notifyExtendedPages(moduleId);
            },
            Qt::QueuedConnection);
    }
    for (const auto& page : std::as_const(context.m_pages)) {
        const QString scoped = pageId(moduleId, page.localId);
        if (!page.controller) {
            // Deleted by module code that ran after the checks. The page
            // keeps its placeholder.
            qCWarning(lcModuleHost).noquote()
                << "ModuleHost: module" << moduleId << "deleted the controller of page" << scoped << "while it loaded";
            continue;
        }
        if (m_controller->bindPage(scoped, page.controller.data(), page.qmlSource)) {
            module->boundPages.append(scoped);
        } else {
            // Unreachable for a live controller after the checks above and
            // canLoadNow's thread check, which cover every other reason the
            // registry refuses a bind. Say so loudly if it ever is, since
            // what was bound before it stays bound.
            qCCritical(lcModuleHost).noquote() << "ModuleHost: module" << moduleId << "page" << scoped
                                               << "passed every check and was still refused by the registry";
        }
    }
    // Its omitted pages leave the sidebar and search. They kept their
    // placeholders, which stay unbound.
    module->omittedPages = omittedPages;
    for (const QString& omittedPage : std::as_const(omittedPages)) {
        m_controller->registry()->setPageHidden(omittedPage, true);
    }
    // Its headless domains count toward the pages it attached them to, now
    // that those pages are bound. One gone by now, or that the application
    // refused, is not tracked and is skipped.
    for (const ModuleContext::DomainAttachment& attachment : std::as_const(context.m_attachments)) {
        if (attachment.domain && m_controller->isTrackedDomain(attachment.domain.data())) {
            m_controller->attachDomainToPage(attachment.domain.data(), pageId(moduleId, attachment.localPageId));
        }
    }
    // Its page toggles, notices and unsaved changes message go to the
    // application now that its pages are bound. One gone by now is recorded
    // as null and skipped. Only the primary module's sidebar header is shown.
    for (const ModuleContext::ToggleRegistration& toggle : std::as_const(context.m_toggles)) {
        const QString scoped = pageId(moduleId, toggle.localPageId);
        module->pageToggles.insert(scoped, toggle.toggle);
        if (toggle.toggle) {
            m_controller->setPageToggle(scoped, toggle.toggle.data());
        }
    }
    for (const QPointer<Notice>& notice : std::as_const(context.m_notices)) {
        if (notice && !module->notices.contains(notice)) {
            module->notices.append(notice);
            m_controller->addNotice(notice.data());
        } else if (!notice) {
            module->notices.append(notice);
        }
    }
    bool addedHeaderControl = prepared.addedHeaderControl;
    for (const ModuleContext::HeaderControlRegistration& control : std::as_const(context.m_headerControls)) {
        if (control.hasObject && !control.object) {
            qCWarning(lcModuleHost).noquote()
                << "ModuleHost: module" << moduleId << "deleted the object of a header control while it loaded";
            continue;
        }
        if (m_controller->addHeaderControl(moduleId, control.qmlSource, control.object.data(), control.order, this)) {
            module->headerControls.append(control);
            addedHeaderControl = true;
            if (control.object) {
                connect(control.object.data(), &QObject::destroyed, this, &ModuleHost::headerControlsChanged,
                        static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
            }
        }
    }
    const bool addedAliases = prepared.addedAliases || !context.m_pageAliases.isEmpty();
    if (!context.m_pageAliases.isEmpty()) {
        module->runtimePageAliases.append(context.m_pageAliases);
    }
    const bool addedContextShortcuts = !context.m_shortcutEntries.isEmpty() || !context.m_shortcutProviders.isEmpty();
    const bool addedShortcuts = prepared.addedShortcuts || addedContextShortcuts;
    if (addedContextShortcuts) {
        module->shortcutEntries.append(context.m_shortcutEntries);
        module->shortcutProviders.append(context.m_shortcutProviders);
        for (const ModuleContext::ShortcutProviderRegistration& provider : std::as_const(context.m_shortcutProviders)) {
            if (provider.isObject && provider.object) {
                connect(provider.object.data(), &QObject::destroyed, this, &ModuleHost::refreshShortcutReferences,
                        static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
            }
        }
    }
    const bool addedShortcutTable = prepared.addedShortcutTable || !context.m_shortcutTableProviders.isEmpty();
    if (!context.m_shortcutTableProviders.isEmpty()) {
        module->shortcutTableProviders.append(context.m_shortcutTableProviders);
    }
    for (const ConfigFileEntry& fileEntry : std::as_const(context.m_configFiles)) {
        if (m_controller->registerConfigFile(fileEntry, this)) {
            module->configFiles.append(fileEntry);
        }
    }
    for (const auto& update : std::as_const(context.m_configFileErrorUpdates)) {
        if (m_controller->updateConfigFileError(moduleId, update.first, update.second)) {
            for (ConfigFileEntry& stored : module->configFiles) {
                if (stored.filePath == update.first) {
                    stored.error = update.second;
                    stored.hasError = !update.second.isEmpty();
                }
            }
        }
    }
    bool addedReleaseNotes = prepared.addedReleaseNotes;
    if (context.m_releaseNotes.has_value()) {
        module->releaseNotes = context.m_releaseNotes;
        addedReleaseNotes = true;
    }
    module->unsavedChangesMessage = context.m_unsavedChangesMessage;
    if (context.m_unsavedChangesMessage) {
        m_controller->addUnsavedChangesMessage(context.m_unsavedChangesMessage.data());
    }
    module->sidebarHeader = context.m_sidebarHeader;
    if (context.m_sidebarHeader) {
        if (context.m_sidebarHeader->hasObject && !context.m_sidebarHeader->object) {
            // Deleted by module code that ran after the checks. A header
            // whose required object is null cannot show, so none is set.
            qCWarning(lcModuleHost).noquote() << "ModuleHost: module" << moduleId
                                              << "deleted the object of its sidebar header while it loaded, so the "
                                                 "header is not shown";
        } else if (isPrimary(*module)) {
            m_controller->setSidebarHeader(context.m_sidebarHeader->qmlSource, context.m_sidebarHeader->object.data());
        } else {
            qCInfo(lcModuleHost).noquote() << "ModuleHost: module" << moduleId
                                           << "set a sidebar header, which is not shown, since it is not the primary "
                                              "module";
        }
    }
    // Asked from now on (ModuleSearch), once the transition below has had the
    // index rebuilt. A notifier has the index rebuilt each time its
    // provider's entries change.
    module->searchProviders = context.m_searchProviders;
    for (const ModuleContext::SearchProviderRegistration& provider : std::as_const(module->searchProviders)) {
        if (auto* const notifier = qobject_cast<SearchProviderNotifier*>(provider.notifier.data())) {
            connect(notifier, &SearchProviderNotifier::entriesChanged, this, &ModuleHost::invalidateSearch,
                    Qt::UniqueConnection);
        }
    }
    // An extension aimed at an omitted page is refused from now on, as for a
    // page that does not exist. Resolved while the module still counts as
    // loading, so what extends the open page loads once the load is over.
    if (!omittedPages.isEmpty()) {
        updateExtensions();
    }
    // Its sections shown on pages whose module is loaded join them: Apply,
    // dirty mark and reset. transition() then tells those pages' ExtensionSlots.
    attachExtensions(*module);
    m_loadingModule.clear();
    const QPointer<ModuleHost> guard(this);
    if (addedAliases) {
        rebuildPageAliases();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (addedShortcuts) {
        rebuildShortcutReferences(true);
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (addedShortcutTable) {
        rebuildShortcutTable();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (addedHeaderControl) {
        Q_EMIT headerControlsChanged();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (addedReleaseNotes) {
        Q_EMIT releaseNotesChanged();
        if (!guard || !m_controller) {
            return true;
        }
    }
    if (preparedNow) {
        Q_EMIT modulePrepared(moduleId);
        if (!guard || !m_controller) {
            return true;
        }
    }
    transition(*module, ModuleState::Loaded, QString());
    if (!guard || !m_controller) {
        return true;
    }
    showSectionsOn(*module);
    if (!guard || !m_controller) {
        return true;
    }
    // A page of another module that a slot opened while this one loaded, for
    // example the target of the mode gate when this module omits the page on
    // screen, loads its module now.
    loadOwedNavigation();
    if (!guard || !m_controller) {
        return true;
    }
    loadOwedExtenders();
    if (!guard || !m_controller) {
        return true;
    }
    if (m_searchProvidersOwed) {
        loadOwedSearchProviders();
    }
    qCInfo(lcModuleHost).noquote() << "ModuleHost: loaded module" << moduleId;
    return true;
}

bool ModuleHost::retryModule(const QString& moduleId)
{
    return retryModule(moduleId, nullptr);
}

bool ModuleHost::retryModule(const QString& moduleId, QString* errorString)
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        if (errorString) {
            *errorString = QStringLiteral("no module %1").arg(moduleId);
        }
        return false;
    }
    if (!canRetry(moduleId)) {
        return loadModule(moduleId, errorString);
    }
    // Checked before the crash memory and the state are cleared, so a retry
    // that cannot run now leaves the module as it was.
    if (!canLoadNow(moduleId, errorString)) {
        return false;
    }
    // Retried all the same when the record cannot be written: the user asked
    // for it, and the module is on screen. Only the next start may disable
    // it again, unless a later write of the record succeeds.
    if (module->state == ModuleState::DisabledAfterCrash && !m_loadRecord->enable(moduleId)) {
        qCWarning(lcModuleHost).noquote() << "ModuleHost: module" << moduleId
                                          << "is retried, but the load record could not be written, so the next start "
                                             "may disable it again";
    }
    transition(*module, ModuleState::Available, QString());
    return loadModule(moduleId, errorString);
}

bool ModuleHost::canRetry(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return false;
    }
    switch (module->state) {
    case ModuleState::DisabledAfterCrash:
        return true;
    case ModuleState::Failed:
        // A failed load keeps nothing it registered, so loading again is
        // safe whenever the module's placeholders are up.
        return module->retryable && module->nodeRegistered;
    case ModuleState::Available:
    case ModuleState::Loaded:
        break;
    }
    return false;
}

void ModuleHost::transition(Module& module, ModuleState state, const QString& reason, bool retryable)
{
    if (module.state == state && module.reason == reason && module.retryable == retryable) {
        return;
    }
    const ModuleState previousState = module.state;
    module.state = state;
    module.reason = reason;
    module.retryable = retryable;
    const quint64 transitions = ++module.transitions;
    if (state == ModuleState::Failed) {
        qCWarning(lcModuleHost).noquote() << "ModuleHost: module" << module.metadata.id << "failed:" << reason;
    }
    // What search lists for a module follows its state (ModuleSearch): its
    // providers once loaded, nothing on its pages once failed. Rebuilt
    // before anyone hears of the change, except inside a SearchBatch (a run
    // of loads for search providers, a module taking its place): there it is
    // rebuilt once the batch is over, and a query typed meanwhile is answered
    // at once, without waiting for that rebuild.
    invalidateSearch();
    const QPointer<ModuleHost> guard(this);
    if (!m_starting && (previousState == ModuleState::Failed) != (state == ModuleState::Failed)) {
        rebuildPageAliases();
        if (!guard) {
            return;
        }
        rebuildShortcutReferences(true);
        if (!guard) {
            return;
        }
        rebuildShortcutTable();
        if (!guard) {
            return;
        }
    }
    if (m_starting) {
        return;
    }
    updateModuleSummaries(true);
    if (!guard || module.transitions != transitions) {
        return;
    }
    Q_EMIT moduleStateChanged(module.metadata.id, state);
    // A slot of that can move the module on (a retry that loads it). The
    // transition it made announced itself and told the pages, so nothing is
    // left to say here.
    if (!guard || module.transitions != transitions) {
        return;
    }
    if (state == ModuleState::Failed) {
        Q_EMIT moduleFailed(module.metadata.id, reason);
    } else if (state == ModuleState::Loaded) {
        Q_EMIT moduleLoaded(module.metadata.id);
    }
    // Its sections on other pages show it loaded, or its error card.
    notifyExtendedPages(module.metadata.id);
}

void ModuleHost::attachExtensions(Module& module)
{
    // No ExtensionSlot shows this host's sections, so none joins Apply or its
    // page's dirty mark: a section that is never shown must not leave the
    // application dirty with nothing on screen to clean it from.
    if (!m_holdsExtensionProvider) {
        return;
    }
    // A copy, so the map cannot change under the walk: registering a domain
    // runs module code (its isDirty, a dirtyChanged slot).
    const QHash<QString, QList<ActiveExtension>> extensionsByPage = m_extensionsByPage;
    for (auto it = extensionsByPage.cbegin(); it != extensionsByPage.cend(); ++it) {
        // Shown only once the page's own module has loaded (extensionsFor).
        // Both that and the extension being active last, so a section that
        // joins here never goes unseen again.
        const std::shared_ptr<Module> pageOwner = m_modules.value(owningModule(it.key()));
        if (!pageOwner || pageOwner->state != ModuleState::Loaded) {
            continue;
        }
        for (const ActiveExtension& extension : it.value()) {
            if (extension.moduleId != module.metadata.id) {
                continue;
            }
            const auto registered = module.extensions.find(extension.localId);
            if (registered == module.extensions.end() || !registered->domain) {
                continue;
            }
            if (!registered->registered) {
                if (!m_controller->registerDomain(registered->domain.data())) {
                    continue;
                }
                registered->registered = true;
            }
            m_controller->attachDomainToPage(registered->domain.data(), it.key());
        }
    }
}

void ModuleHost::notifyExtendedPages(const QString& moduleId)
{
    // The ExtensionSlots read another component's provider, which this host's
    // modules do not change.
    if (!m_controller || !m_holdsExtensionProvider) {
        return;
    }
    // Collected first, so no slot runs while the map is being walked.
    QStringList touched;
    for (auto it = m_extensionsByPage.cbegin(); it != m_extensionsByPage.cend(); ++it) {
        const bool extendsPage = std::any_of(it->cbegin(), it->cend(), [&moduleId](const ActiveExtension& extension) {
            return extension.moduleId == moduleId;
        });
        if (extendsPage) {
            touched.append(it.key());
        }
    }
    for (const QString& page : std::as_const(touched)) {
        m_controller->notifyExtensionsChanged(page);
    }
}

void ModuleHost::indexModule(const Module& module)
{
    // A module that was never placed may share a page id with a page of the
    // host application's, whose keywords are not this module's to set.
    if (!m_search || !module.nodeRegistered) {
        return;
    }
    // Only the pages that took their place in the sidebar: SearchController
    // drops, with a warning, an entry on a page it cannot navigate to. The
    // module's own keywords and its name find every one of its pages, a page
    // placed outside the module's node too, whose breadcrumb does not name
    // the module.
    const PageRegistry* const registry = m_controller->registry();
    QStringList moduleWords = module.metadata.keywords;
    if (!module.metadata.name.isEmpty()) {
        moduleWords.append(module.metadata.name);
    }
    for (const ModulePageMetadata& page : module.metadata.pages) {
        const QString scoped = pageId(module.metadata.id, page.id);
        // A group is no search result, since it has no page to open.
        if (!page.group && registry->hasPage(scoped)) {
            m_search->setPageKeywords(scoped, page.keywords + moduleWords);
        }
    }
}

void ModuleHost::invalidateSearch()
{
    if (!m_search) {
        return;
    }
    if (m_searchBatches > 0) {
        m_searchStale = true;
        return;
    }
    m_search->invalidate();
}

void ModuleHost::loadOwedSearchProviders()
{
    if (!m_search || !m_controller || m_search->query().trimmed().isEmpty()) {
        return;
    }
    // One walk at a time, and none while a module loads, since every load is
    // refused then. A call meanwhile, from a slot of a load (a query typed, a
    // module arriving or offered again), is owed: the walk goes round again,
    // or the load that is running pays it once it is over. None while modules
    // take their place either, since a module loaded then would bind pages
    // that are not in the sidebar yet: start() and addModule pay what that
    // owes once it is over.
    if (m_loadingSearchProviders || !m_loadingModule.isEmpty() || m_placingModules || m_preparingModules) {
        m_searchProvidersOwed = true;
        return;
    }
    m_loadingSearchProviders = true;
    const auto done = qScopeGuard([this] {
        m_loadingSearchProviders = false;
    });
    // The loads' transitions rebuild the index once, at the end.
    const SearchBatch batch(*this);
    do {
        m_searchProvidersOwed = false;
        // Collected afresh each round, since a load can add modules to the
        // map or move them on, and in id order, so the loads run in the same
        // order every time. A module the catalog withdrew in the scan being
        // announced is left for its pluginRemoved, since loading it now
        // could only fail.
        QStringList owed;
        for (auto it = m_modules.cbegin(); it != m_modules.cend(); ++it) {
            const Module& module = *it.value();
            if (module.metadata.searchProviders && module.state == ModuleState::Available
                && m_catalog->plugin(it.key())) {
                owed.append(it.key());
            }
        }
        std::sort(owed.begin(), owed.end());
        for (const QString& moduleId : std::as_const(owed)) {
            QString error;
            if (!loadModule(moduleId, &error)) {
                qCWarning(lcModuleHost).noquote()
                    << "ModuleHost: module" << moduleId << "has search providers but did not load -" << error;
            }
        }
    } while (m_searchProvidersOwed && m_controller && m_search);
}

void ModuleHost::resolveExtensions()
{
    m_extensionsByPage.clear();
    m_refusedExtensions.clear();
    for (auto moduleIt = m_modules.cbegin(); moduleIt != m_modules.cend(); ++moduleIt) {
        const Module& module = *moduleIt.value();
        if (!module.nodeRegistered || !module.installed) {
            continue; // invalid metadata, not placed or removed: nothing of it is shown
        }
        for (const ModuleExtensionMetadata& extension : module.metadata.extensions) {
            const QString scoped = pageId(module.metadata.id, extension.id);
            const QString targetModuleId = extension.target.section(QLatin1Char(':'), 0, 0);
            const QString targetLocalPage = extension.target.section(QLatin1Char(':'), 1);
            const std::shared_ptr<Module> target = m_modules.value(targetModuleId);
            if (!target || !target->installed) {
                continue; // not installed: inactive, and quietly so
            }
            QString reason;
            if (!target->nodeRegistered) {
                reason = QStringLiteral(
                             "its target module %1 is installed but has invalid metadata or could not be "
                             "placed in the sidebar")
                             .arg(targetModuleId);
            } else if (!target->metadata.page(targetLocalPage)) {
                reason = QStringLiteral("its target page %1 does not exist").arg(extension.target);
            } else if (target->omittedPages.contains(extension.target)) {
                reason = QStringLiteral(
                             "its target page %1 does not exist in this application, since its module "
                             "omits it")
                             .arg(extension.target);
            } else if (target->metadata.page(targetLocalPage)->group) {
                reason = QStringLiteral("its target page %1 is a group, which shows no page").arg(extension.target);
            } else if (!m_controller->registry()->hasPage(extension.target)) {
                reason = QStringLiteral("its target page %1 has no place in the sidebar").arg(extension.target);
            } else if (const int offered = target->metadata.slotVersion(targetLocalPage, extension.slot);
                       offered == 0) {
                reason = QStringLiteral("page %1 has no slot %2").arg(extension.target, extension.slot);
            } else if (offered != extension.targetVersion) {
                reason = QStringLiteral("it is built for version %1 of slot %2 on %3, which is at version %4")
                             .arg(QString::number(extension.targetVersion), extension.slot, extension.target,
                                  QString::number(offered));
            }
            if (!reason.isEmpty()) {
                m_refusedExtensions.append({scoped, reason});
                continue;
            }
            m_extensionsByPage[extension.target].append(ActiveExtension{
                module.metadata.id,
                extension.id,
                extension.slot,
                extension.name,
                extension.icon,
                extension.order,
            });
        }
    }
    for (auto it = m_extensionsByPage.begin(); it != m_extensionsByPage.end(); ++it) {
        std::sort(it->begin(), it->end(), [](const ActiveExtension& a, const ActiveExtension& b) {
            if (a.order != b.order) {
                return a.order < b.order;
            }
            if (a.moduleId != b.moduleId) {
                return a.moduleId < b.moduleId;
            }
            return a.localId < b.localId;
        });
    }
    std::sort(m_refusedExtensions.begin(), m_refusedExtensions.end(),
              [](const RefusedExtension& a, const RefusedExtension& b) {
                  return a.id < b.id;
              });
    // Resolution runs again whenever a module comes or goes, so warn once per
    // refused extension and reason, not once per pass. A refusal for another
    // reason than the one last warned about is news, and is warned about.
    for (const RefusedExtension& refused : std::as_const(m_refusedExtensions)) {
        const auto warned = m_warnedExtensions.constFind(refused.id);
        if (warned == m_warnedExtensions.cend() || *warned != refused.reason) {
            m_warnedExtensions.insert(refused.id, refused.reason);
            qCWarning(lcModuleHost).noquote()
                << "ModuleHost: skipping extension" << refused.id << "-" << refused.reason;
        }
    }
}

QHash<QString, QStringList> ModuleHost::extensionIdsByPage() const
{
    QHash<QString, QStringList> ids;
    for (auto it = m_extensionsByPage.cbegin(); it != m_extensionsByPage.cend(); ++it) {
        ids.insert(it.key(), extensionsOn(it.key()));
    }
    return ids;
}

void ModuleHost::updateExtensions()
{
    if (!m_controller) {
        return;
    }
    const QHash<QString, QStringList> before = extensionIdsByPage();
    const QList<RefusedExtension> refusedBefore = m_refusedExtensions;
    resolveExtensions();
    // A module loaded before its target arrived joins that page now. Walked
    // as a copy, like showSectionsOn, since attaching runs module code.
    const QList<std::shared_ptr<Module>> modules = m_modules.values();
    for (const std::shared_ptr<Module>& module : modules) {
        if (module->state == ModuleState::Loaded) {
            attachExtensions(*module);
        }
    }
    const QHash<QString, QStringList> after = extensionIdsByPage();
    const bool refusedChanged = refusedBefore.size() != m_refusedExtensions.size()
        || !std::equal(refusedBefore.cbegin(), refusedBefore.cend(), m_refusedExtensions.cbegin(),
                       [](const RefusedExtension& a, const RefusedExtension& b) {
                           return a.id == b.id && a.reason == b.reason;
                       });
    // Only the pages whose sections changed: a ExtensionSlot rebuilds what it
    // shows on every notice.
    QSet<QString> pages(QSet<QString>(before.keyBegin(), before.keyEnd()));
    pages.unite(QSet<QString>(after.keyBegin(), after.keyEnd()));
    QStringList changed;
    for (const QString& page : std::as_const(pages)) {
        if (before.value(page) != after.value(page)) {
            changed.append(page);
        }
    }
    std::sort(changed.begin(), changed.end());
    // ModuleSearch lists the active extensions as sections, so a live query
    // shows the change before the pages are told. Neither happens for a host
    // whose sections no ExtensionSlot shows (m_holdsExtensionProvider).
    if (!m_holdsExtensionProvider) {
        changed.clear();
    }
    if (!changed.isEmpty()) {
        invalidateSearch();
    }
    if (refusedChanged) {
        Q_EMIT refusedExtensionsChanged();
    }
    for (const QString& page : std::as_const(changed)) {
        m_controller->notifyExtensionsChanged(page);
    }
    // An extension that became active on the open page loads its module now,
    // as opening the page would have.
    if (m_holdsNavigationHook) {
        const QString current = m_controller->currentPageId();
        loadExtenders(current, current, m_navigations);
    }
}

QString ModuleHost::firstPlacedPage(const Module& module) const
{
    for (const ModulePageMetadata& page : module.metadata.pages) {
        const QString scoped = pageId(module.metadata.id, page.id);
        if (m_controller->registry()->hasPage(scoped)) {
            return scoped;
        }
    }
    return QString();
}

QString ModuleHost::statePage(const Module& module) const
{
    const QString own = firstPlacedPage(module);
    if (!own.isEmpty() || m_modulesPage.isEmpty() || !m_controller->registry()->hasPage(m_modulesPage)) {
        return own;
    }
    return m_modulesPage;
}

QVariantList ModuleHost::extensionsFor(const QString& pageId, const QString& slot) const
{
    QVariantList list;
    // A page whose own module is not loaded shows its placeholder instead of
    // its QML, so no section is listed for it.
    const std::shared_ptr<Module> owner = m_modules.value(owningModule(pageId));
    if (!owner || owner->state != ModuleState::Loaded) {
        return list;
    }
    const QList<ActiveExtension> extensions = m_extensionsByPage.value(pageId);
    for (const ActiveExtension& extension : extensions) {
        if (extension.slot != slot) {
            continue;
        }
        const std::shared_ptr<Module> module = m_modules.value(extension.moduleId);
        if (!module) {
            continue;
        }
        // What the state adds comes first, so a section that is not listed
        // costs no lookup of the fields every listed one carries.
        QVariantMap entry;
        switch (module->state) {
        case ModuleState::Available:
            // Not loaded yet. Opening the page, or the extension turning
            // active while the page is open, loads it (loadExtenders).
            continue;
        case ModuleState::Loaded: {
            const auto registered = module->extensions.constFind(extension.localId);
            if (registered == module->extensions.cend()) {
                continue;
            }
            if (!registered->domain) {
                entry.insert(ModuleExtensionEntry::Error, QStringLiteral("the section's staging domain was deleted"));
                break;
            }
            entry.insert(ModuleExtensionEntry::QmlSource, registered->qmlSource);
            entry.insert(ModuleExtensionEntry::Domain, QVariant::fromValue<QObject*>(registered->domain.data()));
            break;
        }
        case ModuleState::DisabledAfterCrash:
            entry.insert(ModuleExtensionEntry::ModuleFailed, true);
            entry.insert(ModuleExtensionEntry::DisabledAfterCrash, true);
            entry.insert(ModuleExtensionEntry::Error, module->reason);
            break;
        case ModuleState::Failed:
            entry.insert(ModuleExtensionEntry::ModuleFailed, true);
            entry.insert(ModuleExtensionEntry::Error, module->reason);
            break;
        }
        entry.insert(ModuleExtensionEntry::Id, ModuleHost::pageId(extension.moduleId, extension.localId));
        entry.insert(ModuleExtensionEntry::ModuleId, extension.moduleId);
        entry.insert(ModuleExtensionEntry::ModuleName, module->metadata.name);
        entry.insert(ModuleExtensionEntry::Name, extension.name);
        entry.insert(ModuleExtensionEntry::Icon, extension.icon);
        entry.insert(ModuleExtensionEntry::Order, extension.order);
        const QString statePageId = statePage(*module);
        entry.insert(ModuleExtensionEntry::ModulePageId, statePageId);
        if (!statePageId.isEmpty() && statePageId == m_modulesPage) {
            entry.insert(ModuleExtensionEntry::ModulePageAction, m_modulesPageAction);
        }
        list.append(entry);
    }
    return list;
}

QList<ModuleHost::RefusedExtension> ModuleHost::refusedExtensions() const
{
    return m_refusedExtensions;
}

QStringList ModuleHost::extensionsOn(const QString& pageId) const
{
    QStringList ids;
    const QList<ActiveExtension> extensions = m_extensionsByPage.value(pageId);
    for (const ActiveExtension& extension : extensions) {
        ids.append(ModuleHost::pageId(extension.moduleId, extension.localId));
    }
    return ids;
}

void ModuleHost::disableAfterCrash(Module& module)
{
    transition(module, ModuleState::DisabledAfterCrash,
               QStringLiteral("it was loading when the app last stopped unexpectedly"));
}

QStringList ModuleHost::moduleIds() const
{
    QStringList ids = m_modules.keys();
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::optional<ModuleHost::ModuleState> ModuleHost::state(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return std::nullopt;
    }
    return module->state;
}

QString ModuleHost::stateReason(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    return module ? module->reason : QStringLiteral("no module %1").arg(moduleId);
}

std::optional<ModuleMetadata> ModuleHost::metadata(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return std::nullopt;
    }
    return module->metadata;
}

QList<PhosphorRegistry::RefusedPlugin> ModuleHost::refusedModules() const
{
    return m_catalog->refused();
}

QList<StagingDomain*> ModuleHost::moduleDomains(const QString& moduleId) const
{
    QList<StagingDomain*> domains;
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (module) {
        for (const QPointer<StagingDomain>& domain : module->domains) {
            domains.append(domain.data());
        }
    }
    return domains;
}

QList<ModuleHost::ModuleExtension> ModuleHost::moduleExtensions(const QString& moduleId) const
{
    QList<ModuleExtension> extensions;
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return extensions;
    }
    for (const ModuleExtensionMetadata& declared : module->metadata.extensions) {
        const auto registered = module->extensions.constFind(declared.id);
        if (registered != module->extensions.cend()) {
            extensions.append(ModuleExtension{declared.id, registered->qmlSource, registered->domain.data()});
        }
    }
    return extensions;
}

PhosphorConfig::IBackend*
ModuleHost::sharedConfigBackend(const QString& path,
                                const std::function<std::unique_ptr<PhosphorConfig::IBackend>(const QString&)>& create)
{
    // The backends went with the ApplicationController.
    if (!m_configBackends) {
        return nullptr;
    }
    return m_configBackends->shared(path, create);
}

PhosphorConfig::IBackend* ModuleHost::configBackend(const QString& path) const
{
    // No backends once the ApplicationController is gone. And no module can
    // have opened a relative path (ModuleContext::configBackend refuses one),
    // while resolving it against the working directory could name a file
    // one did open.
    if (!m_configBackends || !QDir::isAbsolutePath(path)) {
        return nullptr;
    }
    return m_configBackends->find(path);
}

QList<ISearchProvider*> ModuleHost::searchProviders(const QString& moduleId) const
{
    QList<ISearchProvider*> providers;
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (module) {
        for (const ModuleContext::SearchProviderRegistration& provider : module->searchProviders) {
            if (!provider.isObject || provider.object) {
                providers.append(provider.provider);
            }
        }
    }
    return providers;
}

QStringList ModuleHost::boundPages(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    return module ? module->boundPages : QStringList();
}

QHash<QString, PageToggle*> ModuleHost::pageToggles(const QString& moduleId) const
{
    QHash<QString, PageToggle*> toggles;
    if (const std::shared_ptr<Module> module = m_modules.value(moduleId)) {
        for (auto it = module->pageToggles.cbegin(); it != module->pageToggles.cend(); ++it) {
            toggles.insert(it.key(), it.value().data());
        }
    }
    return toggles;
}

QList<Notice*> ModuleHost::notices(const QString& moduleId) const
{
    QList<Notice*> notices;
    if (const std::shared_ptr<Module> module = m_modules.value(moduleId)) {
        for (const QPointer<Notice>& notice : std::as_const(module->notices)) {
            notices.append(notice.data());
        }
    }
    return notices;
}

Notice* ModuleHost::unsavedChangesMessage(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    return module ? module->unsavedChangesMessage.data() : nullptr;
}

std::optional<ModuleHost::SidebarHeader> ModuleHost::sidebarHeader(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module || !module->sidebarHeader) {
        return std::nullopt;
    }
    return SidebarHeader{module->sidebarHeader->qmlSource, module->sidebarHeader->object.data()};
}

bool ModuleHost::isPrepared(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    return module && module->prepared;
}

QList<ApplicationController::HeaderControl> ModuleHost::headerControls(const QString& moduleId) const
{
    QList<ApplicationController::HeaderControl> list;
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return list;
    }
    for (const ModuleContext::HeaderControlRegistration& reg : std::as_const(module->headerControls)) {
        if (reg.hasObject && !reg.object) {
            continue;
        }
        list.append(ApplicationController::HeaderControl{moduleId, reg.qmlSource, reg.object.data(), reg.order});
    }
    return list;
}

QList<ApplicationController::HeaderControl> ModuleHost::headerControls() const
{
    return m_controller ? m_controller->headerControls() : QList<ApplicationController::HeaderControl>();
}

QString ModuleHost::resolvePageAlias(const QString& address) const
{
    if (address.isEmpty()) {
        return address;
    }
    if (const auto exact = m_resolvedPageAliases.constFind(address); exact != m_resolvedPageAliases.cend()) {
        return *exact;
    }
    const qsizetype hash = address.indexOf(QLatin1Char('#'));
    if (hash <= 0) {
        return address;
    }
    const QString page = address.left(hash);
    const QString anchor = address.mid(hash + 1);
    const auto mappedIt = m_resolvedPageAliases.constFind(page);
    if (mappedIt == m_resolvedPageAliases.cend()) {
        return address;
    }
    const QString& mapped = *mappedIt;
    const qsizetype mappedHash = mapped.indexOf(QLatin1Char('#'));
    const QString mappedPage = mappedHash < 0 ? mapped : mapped.left(mappedHash);
    return anchor.isEmpty() ? mappedPage : (mappedPage + QLatin1Char('#') + anchor);
}

QHash<QString, QString> ModuleHost::pageAliases() const
{
    return m_resolvedPageAliases;
}

QList<ShortcutReferenceEntry> ModuleHost::shortcutReferences() const
{
    QList<ShortcutReferenceEntry> list;
    list.reserve(m_cachedShortcuts.size());
    for (const ResolvedShortcut& item : m_cachedShortcuts) {
        list.append(item.entry);
    }
    return list;
}

QVariantList ModuleHost::shortcutReferencesData() const
{
    QVariantList list;
    list.reserve(m_cachedShortcuts.size());
    for (const ResolvedShortcut& item : m_cachedShortcuts) {
        QVariantMap map;
        map.insert(QStringLiteral("moduleId"), item.moduleId);
        map.insert(QStringLiteral("section"), item.entry.section);
        map.insert(QStringLiteral("key"), item.entry.key);
        map.insert(QStringLiteral("action"), item.entry.action);
        map.insert(QStringLiteral("order"), item.entry.order);
        list.append(std::move(map));
    }
    return list;
}

void ModuleHost::refreshShortcutReferences()
{
    rebuildShortcutReferences(true);
}

QVariantList ModuleHost::moduleSummaries() const
{
    return m_cachedModuleSummaries;
}

void ModuleHost::updateModuleSummaries(bool emitSignal)
{
    QList<std::pair<QString, std::shared_ptr<Module>>> known;
    known.reserve(m_modules.size());
    for (auto it = m_modules.cbegin(); it != m_modules.cend(); ++it) {
        known.append({it.key(), it.value()});
    }
    std::sort(known.begin(), known.end(), [this](const auto& a, const auto& b) {
        const bool aPrimary = !m_primaryModule.isEmpty() && a.first == m_primaryModule;
        const bool bPrimary = !m_primaryModule.isEmpty() && b.first == m_primaryModule;
        if (aPrimary != bPrimary) {
            return aPrimary;
        }
        if (a.second->metadata.order != b.second->metadata.order) {
            return a.second->metadata.order < b.second->metadata.order;
        }
        const QString aAppName = a.second->metadata.displayAppName();
        const QString bAppName = b.second->metadata.displayAppName();
        const QString& aName = aAppName.isEmpty() ? a.first : aAppName;
        const QString& bName = bAppName.isEmpty() ? b.first : bAppName;
        const int byName = m_collator.compare(aName, bName);
        if (byName != 0) {
            return byName < 0;
        }
        return a.first < b.first;
    });

    const auto stateToString = [](ModuleState state) -> QString {
        switch (state) {
        case ModuleState::Available:
            return QStringLiteral("available");
        case ModuleState::Loaded:
            return QStringLiteral("loaded");
        case ModuleState::Failed:
            return QStringLiteral("failed");
        case ModuleState::DisabledAfterCrash:
            return QStringLiteral("stopped");
        }
        return QStringLiteral("failed");
    };

    QVariantList next;
    QSet<QString> seenIds;
    for (const auto& [key, module] : std::as_const(known)) {
        const QString id = module->metadata.id.isEmpty() ? key : module->metadata.id;
        seenIds.insert(id);
        QVariantMap map;
        map.insert(QStringLiteral("id"), id);
        const QString appName = module->metadata.displayAppName();
        map.insert(QStringLiteral("name"), appName.isEmpty() ? id : appName);
        map.insert(QStringLiteral("version"), module->metadata.version);
        map.insert(QStringLiteral("state"), stateToString(module->state));
        map.insert(QStringLiteral("reason"), module->reason);
        map.insert(QStringLiteral("canRetry"), canRetry(key));
        next.append(std::move(map));
    }

    QList<PhosphorRegistry::RefusedPlugin> refusedList = m_lastRefused;
    std::stable_sort(refusedList.begin(), refusedList.end(),
                     [](const PhosphorRegistry::RefusedPlugin& a, const PhosphorRegistry::RefusedPlugin& b) {
                         return a.id < b.id;
                     });
    for (const PhosphorRegistry::RefusedPlugin& refused : std::as_const(refusedList)) {
        const QString id = refused.id;
        if (id.isEmpty() || seenIds.contains(id)) {
            continue;
        }
        seenIds.insert(id);
        QString name = id;
        QString version;
        if (const std::shared_ptr<RefusedEntry> entry = m_refusedPages.value(id)) {
            if (!entry->appName.isEmpty()) {
                name = entry->appName;
            } else if (!entry->title.isEmpty()) {
                name = entry->title;
            }
            version = entry->version;
        }
        QVariantMap map;
        map.insert(QStringLiteral("id"), id);
        map.insert(QStringLiteral("name"), name);
        map.insert(QStringLiteral("version"), version);
        map.insert(QStringLiteral("state"), QStringLiteral("refused"));
        map.insert(QStringLiteral("reason"), refused.reason);
        map.insert(QStringLiteral("canRetry"), false);
        next.append(std::move(map));
    }

    if (next == m_cachedModuleSummaries) {
        return;
    }
    m_cachedModuleSummaries = std::move(next);
    if (emitSignal && !m_starting) {
        Q_EMIT moduleSummariesChanged();
    }
}

ShortcutTableModel* ModuleHost::shortcutTable() const
{
    return m_shortcutTable;
}

void ModuleHost::rebuildShortcutTable()
{
    if (!m_shortcutTable) {
        return;
    }
    QList<std::shared_ptr<Module>> ordered;
    for (auto it = m_modules.cbegin(); it != m_modules.cend(); ++it) {
        const std::shared_ptr<Module>& module = it.value();
        if (module->nodeRegistered && module->installed && module->state != ModuleState::Failed) {
            ordered.append(module);
        }
    }
    std::sort(ordered.begin(), ordered.end(), [this](const auto& a, const auto& b) {
        const bool aPrimary = isPrimary(*a);
        const bool bPrimary = isPrimary(*b);
        if (aPrimary != bPrimary) {
            return aPrimary;
        }
        return moduleSortsBefore(*a, *b);
    });

    QList<ShortcutTableModel::ProviderBinding> bindings;
    for (const std::shared_ptr<Module>& module : std::as_const(ordered)) {
        for (const ModuleContext::ShortcutTableProviderRegistration& reg :
             std::as_const(module->shortcutTableProviders)) {
            if (!reg.provider || (reg.isObject && !reg.object)) {
                continue;
            }
            ShortcutTableModel::ProviderBinding binding;
            binding.moduleId = module->metadata.id;
            binding.provider = reg.provider;
            binding.providerObject = reg.object;
            binding.isProviderObject = reg.isObject;
            binding.notifier = reg.notifier;
            bindings.append(std::move(binding));
        }
    }
    m_shortcutTable->setModuleProviders(std::move(bindings));
}

QVariantList ModuleHost::configFiles() const
{
    return m_controller ? m_controller->configFilesData() : QVariantList();
}

QList<ConfigFileEntry> ModuleHost::configFileEntries() const
{
    return m_controller ? m_controller->configFiles() : QList<ConfigFileEntry>();
}

bool ModuleHost::updateConfigFileError(const QString& ownerId, const QString& filePath, const QString& error)
{
    if (!m_controller) {
        return false;
    }
    const bool updated = m_controller->updateConfigFileError(ownerId, filePath, error);
    if (updated) {
        if (const std::shared_ptr<Module> module = m_modules.value(ownerId)) {
            for (ConfigFileEntry& stored : module->configFiles) {
                if (stored.filePath == filePath) {
                    stored.error = error;
                    stored.hasError = !error.isEmpty();
                }
            }
        }
    }
    return updated;
}

bool ModuleHost::hasModuleConfigFile(const QString& moduleId, const QString& filePath) const
{
    if (const std::shared_ptr<Module> module = m_modules.value(moduleId)) {
        for (const ConfigFileEntry& entry : std::as_const(module->configFiles)) {
            if (entry.filePath == filePath) {
                return true;
            }
        }
    }
    return false;
}

std::optional<ReleaseNotesSource> ModuleHost::releaseNotes(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    if (!module) {
        return std::nullopt;
    }
    return module->releaseNotes;
}

QStringList ModuleHost::omittedPages(const QString& moduleId) const
{
    const std::shared_ptr<Module> module = m_modules.value(moduleId);
    return module ? module->omittedPages : QStringList();
}

bool ModuleHost::isPrimary(const Module& module) const
{
    return !m_primaryModule.isEmpty() && module.metadata.id == m_primaryModule;
}

QString ModuleHost::moduleRoot(const Module& module) const
{
    return isPrimary(module) ? QString() : module.metadata.id;
}

qsizetype ModuleHost::primaryPageSlot() const
{
    return siblingSlot(QString(), [](const QString& siblingId) {
        return siblingId.startsWith(CategoryPrefix);
    });
}

} // namespace PhosphorControl

#include "modulehost.moc"
