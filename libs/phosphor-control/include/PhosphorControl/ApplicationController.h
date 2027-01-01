// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "PhosphorControl/ConfigFileEntry.h"
#include "PhosphorControl/Notice.h"
#include "PhosphorControl/PageRegistry.h"
#include "PhosphorControl/PageToggle.h"
#include "phosphorcontrol_export.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

#include <functional>

namespace PhosphorControl {

class PageController;
class StagingDomain;

/**
 * Top-level orchestrator for a phosphor-control application.
 *
 * Owns the PageRegistry, the set of registered StagingDomains (including
 * the ones embedded in PageControllers), and the current page selection.
 *
 * Recomputes a global dirty flag whenever any domain's dirtyChanged()
 * fires, drives applyAll() / discardAll() across all domains, and dispatches
 * a per-page resetToDefaults() to the current page only: its controller and
 * the domains attached to it (attachDomainToPage).
 *
 * The mode gate runs when the visible set changes (a simple or advanced
 * flip, or PageRegistry::setPageHidden) and the current page is no longer
 * allowed in the current mode. The controller then moves to the first page
 * in this list that exists.
 * 1. The counterpart of the page, when that page is allowed.
 * 2. The first visible page under the nearest allowed ancestor.
 * 3. The first visible page of the sidebar.
 *
 * The page that it leaves is not added to the back history. A pending
 * deep-link anchor stays only when the move lands on the counterpart.
 *
 * Apps typically subclass this to declare their pages in the constructor.
 * Note that titles passed to registerPage must already be translated by
 * the caller (the subclass uses its own QObject::tr() context — this
 * library deliberately does not provide a translation context for app
 * strings):
 *
 *   auto *page = new MyPage(this);
 *   registerPage(page, {}, MyApp::tr("My Page"), QUrl(QStringLiteral("qrc:/MyPage.qml")));
 */
class PHOSPHORCONTROL_EXPORT ApplicationController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(PhosphorControl::PageRegistry* registry READ registry CONSTANT)
    Q_PROPERTY(bool dirty READ isDirty NOTIFY dirtyChanged)
    Q_PROPERTY(QString currentPageId READ currentPageId WRITE setCurrentPageId NOTIFY currentPageIdChanged)
    Q_PROPERTY(bool canGoBack READ canGoBack NOTIFY historyChanged)
    Q_PROPERTY(bool canGoForward READ canGoForward NOTIFY historyChanged)
    Q_PROPERTY(bool applying READ isApplying NOTIFY applyingChanged)
    Q_PROPERTY(bool discarding READ isDiscarding NOTIFY discardingChanged)
    Q_PROPERTY(QList<PhosphorControl::Notice*> notices READ notices NOTIFY noticesChanged)
    Q_PROPERTY(QString unsavedChangesMessage READ unsavedChangesMessage NOTIFY unsavedChangesMessageChanged)
    Q_PROPERTY(QUrl sidebarHeaderSource READ sidebarHeaderSource NOTIFY sidebarHeaderChanged)
    Q_PROPERTY(QObject* sidebarHeaderObject READ sidebarHeaderObject NOTIFY sidebarHeaderChanged)
    Q_PROPERTY(QVariantList headerControls READ headerControlsData NOTIFY headerControlsChanged)
    Q_PROPERTY(QVariantList configFiles READ configFilesData NOTIFY configFilesChanged)

public:
    /// A QML control contributed to the trailing area of the window's header
    /// bar (SettingsAppWindow).
    struct HeaderControl
    {
        QString moduleId;
        QUrl qmlSource;
        /// Optional context object passed as `headerObject` to the QML
        /// component. Null when none was given.
        QObject* object = nullptr;
        int order = 0;

        bool operator==(const HeaderControl&) const = default;
    };
    explicit ApplicationController(QObject* parent = nullptr);
    ~ApplicationController() override;

    PageRegistry* registry() const;

    bool isDirty() const;

    /// True while applyAllAsync is in flight (at least one domain's
    /// applyResult hasn't landed yet). UnsavedChangesFooter binds to
    /// this to swap "Save" → "Saving…" with the action disabled.
    bool isApplying() const;
    /// True while discardAllAsync is in flight — symmetric with
    /// isApplying.
    bool isDiscarding() const;

    QString currentPageId() const;
    void setCurrentPageId(const QString& id);

    /** Browser-style navigation history over `currentPageId`.
     *
     *  Every ORDINARY page change (sidebar click, deep link, CLI --page,
     *  gotoPrevious/NextPage, …) pushes the page it left onto the back
     *  stack and clears the forward stack — exactly the browser model.
     *  `goBack()` / `goForward()` move along the recorded trail without
     *  re-recording (they shuffle entries between the two stacks instead).
     *  Both return the page id landed on, or an empty string when there
     *  was nowhere to go. Stale entries are skipped and dropped: pages the
     *  current simple/advanced tier hides (landing on one lets the app's
     *  mode gate bounce the user to a different page, so the returned id
     *  would not match where they ended up). The cap of MaxHistoryEntries applies
     *  when RECORDING ordinary navigation — the oldest entry falls off
     *  first; a history move only transfers an entry between the two
     *  stacks, so it conserves total depth. */
    bool canGoBack() const;
    bool canGoForward() const;
    Q_INVOKABLE QString goBack();
    Q_INVOKABLE QString goForward();

private:
    /// One step along the recorded trail: pop from @p from, push the page
    /// being left onto @p to, navigate. goBack/goForward differ only in
    /// which stack is which.
    QString stepHistory(QStringList& from, QStringList& to);
    /// True iff a recorded history entry is still somewhere the user can be
    /// sent: registered, not the current page, and not hidden by the current
    /// simple/advanced tier. Shared by stepHistory's skip loop AND by
    /// canGoBack/canGoForward, so the capability flags cannot promise a move
    /// the step then declines to make.
    bool isUsableHistoryEntry(const QString& id) const;

public:
    /** Deep-link reveal latch (generic — every settings app built on this
     *  shell gets deep-link-to-anchor for free).
     *
     *  `setPendingAnchor` stashes a transient "reveal this anchor once its
     *  page is built and current" request. `PageHost` consumes it via
     *  `takePendingAnchor()` when the target page's Loader is ready + current
     *  (and immediately when the page is already active, via the
     *  `pendingAnchorChanged` signal), then invokes the page item's
     *  `revealAnchor(anchor)` contract. The pending request is cleared
     *  automatically when navigation moves to a different page
     *  (discard-on-navigate-away), so a never-reached deep link never fires
     *  on the wrong page. The fragment is NOT part of `currentPageId` — page
     *  identity stays fragment-free so existing id comparisons are unaffected. */
    void setPendingAnchor(const QString& pageId, const QString& anchor);
    /// Returns + clears the pending anchor iff it targets `pageId`; otherwise
    /// returns an empty string (consume-once).
    Q_INVOKABLE QString takePendingAnchor(const QString& pageId);

    /** Register a page in the sidebar. The page is also tracked as a
     *  staging domain. The controller's parent is reassigned to this
     *  ApplicationController if it has none.
     *
     *  When `isCollapsible` is true the sidebar renders this entry as
     *  an inline-expandable category header rather than a drill-down
     *  target — children appear indented under it instead of replacing
     *  the list.
     *
     *  When `hasDividerAfter` is true the sidebar draws a horizontal
     *  divider line immediately after this row (suppressed while a
     *  search filter is active). Used for visual grouping of long
     *  flat sections.
     *
     *  `visibility` declares the page's simple/advanced tier at
     *  registration — the canonical way to classify a page (see
     *  PageRegistry::PageVisibility). `counterpartId` names the page's
     *  other-mode equivalent for mode-flip redirects (see
     *  PageRegistry::Entry::counterpartId); it may reference a page
     *  registered later, so it is stored unvalidated. */
    void registerPage(PageController* page, const QString& parentId, const QString& title, const QUrl& qmlSource,
                      const QString& iconSource = QString(), bool isCollapsible = false, bool hasDividerAfter = false,
                      PageRegistry::PageVisibility visibility = PageRegistry::PageVisibility::Always,
                      const QString& counterpartId = QString());

    /** Register a headless staging domain (no sidebar entry).
     *  Used for cross-cutting state shared across multiple pages. Returns
     *  false, with a warning, for a null domain, one from another thread,
     *  or one already tracked (a registered page's controller is tracked
     *  already). */
    bool registerDomain(StagingDomain* domain);
    /// True iff @p domain is tracked: a registered page's controller or a
    /// registered headless domain.
    [[nodiscard]] bool isTrackedDomain(const StagingDomain* domain) const;

    /// Give the already-registered page @p id its real controller and QML
    /// source (PageRegistry::bindPage, which also refuses a controller whose
    /// id() is not @p id), and track the controller like a registered page.
    /// The controller it replaces stops being tracked as a staging domain,
    /// since it no longer has a page; its QObject parent is left alone. A
    /// parentless controller is adopted on success only. Used when a control
    /// module loads into placeholder pages. Like PageRegistry::bindPage, an
    /// accepted bind also sets the page's PageRegistry::Entry::passesContext,
    /// so the page's QML must declare `controller` and `settingsApp`.
    bool bindPage(const QString& id, PageController* controller, const QUrl& qmlSource);

    /// Called with the target page id when setCurrentPageId moves to a known
    /// page other than the current one, before the move is recorded and
    /// before currentPageIdChanged is emitted. ModuleHost uses it to load a
    /// page's module synchronously, so the page host sees the real page. When
    /// the hook (or anything it reaches) navigates on its own, that newer
    /// navigation stands and the one that called the hook is dropped.
    using NavigationHook = std::function<void(const QString& pageId)>;
    /// Install @p hook on behalf of @p owner. There is one hook: while another
    /// live owner holds it, this warns and returns false. The hook is never
    /// called once @p owner is destroyed.
    bool setNavigationHook(QObject* owner, NavigationHook hook);
    /// Remove the hook if @p owner installed it. A no-op otherwise.
    void clearNavigationHook(const QObject* owner);

    /// Count @p domain as part of page @p pageId: dirtyPageIds() lists the
    /// page while the domain is dirty. On the page, resetCurrentPage() resets
    /// the domain, and discardCurrentPage() discards it when it is dirty. A
    /// page whose controller covers @p pageId (PageController::coveredPageIds)
    /// counts the domain too. Used for a section another module adds to the
    /// page (a module extension). Refused, with a warning, for a domain that
    /// is not tracked (registerDomain) or a page that is not registered. The
    /// attachment lasts while the domain is tracked.
    void attachDomainToPage(StagingDomain* domain, const QString& pageId);

    /// The sections other modules add to slot @p slot of page @p pageId, for
    /// ExtensionSlot and TabExtensionSlot. Each entry is a map with id,
    /// moduleId, moduleName, name, icon, order and modulePageId (a page of the
    /// section's module, else the page of ModuleHost::setModulesPage(), empty
    /// when neither is in the sidebar; for the page of the host, modulePageAction
    /// is the text of the button that opens it), plus either
    /// qmlSource and domain for a section that can be shown, or error for one
    /// that cannot, with moduleFailed set when the reason is that its module
    /// did not load and disabledAfterCrash when that module is turned off after
    /// a crash. Empty without an extension provider.
    Q_INVOKABLE QVariantList extensionsFor(const QString& pageId, const QString& slot) const;
    using ExtensionProvider = std::function<QVariantList(const QString& pageId, const QString& slot)>;
    /// Install @p provider on behalf of @p owner. There is one provider: while
    /// another live owner holds it, this warns and returns false. The
    /// provider is never called once @p owner is destroyed.
    bool setExtensionProvider(QObject* owner, ExtensionProvider provider);
    /// Remove the provider if @p owner installed it. A no-op otherwise. It
    /// does not notify, since only the owner knows which pages had sections.
    void clearExtensionProvider(const QObject* owner);
    /// Tell ExtensionSlots on page @p pageId to read extensionsFor again.
    void notifyExtensionsChanged(const QString& pageId);

    /** Navigate to the previous / next navigable page (one with a
     *  qmlSource) in the order the sidebar draws the tree
     *  (PageRegistry::pagesInTreeOrder). The current page is skipped;
     *  the list wraps at boundaries. Returns the id we landed on, or an
     *  empty string if there's nowhere to go, including when the current
     *  page is the only navigable one.
     *
     *  When the current page is not in the navigable list (e.g. unset
     *  at startup or pointing at a non-navigable category), gotoPrevious
     *  wraps to the last page and gotoNext wraps to the first. */
    Q_INVOKABLE QString gotoPreviousPage();
    Q_INVOKABLE QString gotoNextPage();

    /** Walk the parent chain from the registered entry for `id` to the
     *  top level. Returns the chain ordered root-first, EXCLUDING `id`
     *  itself. Used by consumers to restore sidebar drill state at
     *  startup (e.g. given a restored activePage of
     *  "snapping-behavior", produces ["snapping"]). */
    Q_INVOKABLE QStringList parentChainFor(const QString& id) const;

    /** The page's title path: every ancestor title root-first, then the
     *  page's own title, joined with titlePathSeparator(), which search
     *  results use too. A bare title is not enough to name a page in a
     *  toast once several pages share one. Unknown ids and ancestors with
     *  no title contribute nothing, so an unregistered id yields an empty
     *  string. */
    Q_INVOKABLE QString titlePathFor(const QString& id) const;
    /// The separator between the titles of a page path (U+203A), shared by
    /// titlePathFor and SearchController's result breadcrumbs.
    static QString titlePathSeparator();

    /** Ids of every registered page whose controller, or a domain attached
     *  to it (attachDomainToPage), is still dirty. Read on demand: nothing
     *  notifies when one page's dirty state changes.
     *
     *  Lives here rather than as a QML walk over allPagesData() +
     *  controller(id): `isDirty()` is NOT Q_INVOKABLE (StagingDomain exposes it
     *  only through the `dirty` Q_PROPERTY, deliberately, to avoid a duplicate
     *  metaobject entry), so the QML form threw a TypeError on the first
     *  non-null controller. The lib has no QML test harness, so that shipped
     *  green and silently swallowed the apply-on-close failure path it fed.
     *  In C++ the compiler checks it and a unit test covers it. */
    Q_INVOKABLE QStringList dirtyPageIds() const;
    /// True when the page @p id, or a page under it at any depth, is dirty:
    /// its controller is, or a domain attached to it (attachDomainToPage). Every
    /// page under it counts, also one that the current mode or setPageHidden
    /// hides, so a row stands for what it holds. A group, whose placeholder is
    /// never dirty, is dirty through its children. False for an unknown id.
    /// The sidebar shows it as the dirty badge of a row (Sidebar.dirtyBadges).
    /// dirtyPagesChanged says when it can answer otherwise.
    Q_INVOKABLE bool isPageDirty(const QString& id) const;
    /// True when the page @p id itself is dirty: its controller is, or a
    /// domain attached to it (attachDomainToPage) or to a page that its
    /// controller covers (PageController::coveredPageIds). The pages under it do not
    /// count. It tells whether discardCurrentPage() on the page has anything
    /// to discard. False for an unknown id. dirtyPagesChanged says when it
    /// can answer otherwise.
    Q_INVOKABLE bool isPageOwnDirty(const QString& id) const;
    /// True when resetCurrentPage() on the page @p id changes something: its
    /// controller, or a domain attached to it or to a page that its controller
    /// covers (PageController::coveredPageIds), supports a reset
    /// (StagingDomain::supportsReset). A host shows its Reset of the page
    /// only then. False for an unknown id. dirtyPagesChanged says when it can
    /// answer otherwise.
    Q_INVOKABLE bool canResetPage(const QString& id) const;

    /// Show @p text, translated, for a short time in the window, for example
    /// to say that an action failed. Emits notificationRequested, which
    /// SettingsAppWindow shows as a passive notification. Empty text shows
    /// nothing and emits nothing. A module calls it through
    /// ModuleContext::application().
    Q_INVOKABLE void notify(const QString& text);

    /// Say that a module wrote files of its settings outside a save, for
    /// example to restore the defaults or to import a file. Emits
    /// filesWritten. Call it after the files are complete on disk. A save
    /// needs no call, because applyAllComplete announces it.
    Q_INVOKABLE void notifyFilesWritten();

    /// Show @p notice in the window while its text is not empty
    /// (SettingsAppWindow puts a banner above the page), in the order of the
    /// calls. Returns false, with a warning, for a null notice, one added
    /// already and one from another thread. A notice with no QObject parent is
    /// adopted. A notice that is destroyed leaves the list.
    bool addNotice(Notice* notice);
    /// Remove @p notice from the window's banner list. Returns true when
    /// @p notice was present and removed.
    bool removeNotice(Notice* notice);
    /// The notices addNotice() added that are still there, in their order,
    /// with an empty text or not.
    [[nodiscard]] QList<Notice*> notices() const;

    /// Use the text of @p message for the unsaved changes footer while it is
    /// not empty (see unsavedChangesMessage). Returns false, with a warning,
    /// for a null message, one added already and one from another thread. A
    /// message with no QObject parent is adopted. A message that is destroyed
    /// stops counting.
    bool addUnsavedChangesMessage(Notice* message);
    /// The texts of the messages of addUnsavedChangesMessage() that are not
    /// empty, in the order of the calls, joined with a space. Empty when there
    /// are none. UnsavedChangesFooter shows it in place of "Unsaved changes"
    /// while there are unsaved changes, unless the window sets its own
    /// message (SettingsAppWindow.unsavedChangesMessage), which comes first.
    [[nodiscard]] QString unsavedChangesMessage() const;

    /// Give the sidebar row of page @p pageId the switch @p toggle, or remove
    /// the switch with null. A group page can have one too. Replaces a switch
    /// that the page had. Returns false, with a warning, for a page that is
    /// not registered and a toggle from another thread. A toggle with no
    /// QObject parent is adopted. A toggle that is destroyed leaves its page.
    bool setPageToggle(const QString& pageId, PageToggle* toggle);
    /// The switch of the row of page @p pageId, or null. pageTogglesChanged
    /// says when it can answer otherwise.
    Q_INVOKABLE PhosphorControl::PageToggle* pageToggle(const QString& pageId) const;

    /// Show the QML component at @p qmlSource at the top of the sidebar, above
    /// the search field, or nothing with an empty URL. The sidebar creates the
    /// component with @p object as its `headerObject` property, which the root
    /// of the component must declare (QtObject, and it may be required). It
    /// also sets `settingsApp`, the ApplicationController, and `compact`, the
    /// state of the icon-only rail, if the root declares them. A root that
    /// declares `compact` stays visible in the rail. A header that the
    /// application sets on the sidebar itself (Sidebar.headerContent) comes
    /// first. Replaces the header that was set, and emits nothing when the
    /// source and the object are the ones set already. Returns false, with a
    /// warning, for a relative URL and for an object from another thread.
    /// An object with no QObject parent is adopted.
    bool setSidebarHeader(const QUrl& qmlSource, QObject* object);
    [[nodiscard]] QUrl sidebarHeaderSource() const;
    /// The object of the sidebar header, or null when there is none or it was
    /// destroyed.
    [[nodiscard]] QObject* sidebarHeaderObject() const;

    /// Add a QML control to the trailing area of the window's header bar
    /// (SettingsAppWindow). When @p object is non-null, the component is
    /// created with @p object as its `headerObject` initial property (so it
    /// may declare `required property QtObject headerObject`). When @p object
    /// is null, `headerObject` is assigned only if declared. `settingsApp` is
    /// assigned if declared. Controls sort by @p order ascending, then
    /// @p moduleId, then registration order.
    ///
    /// Returns false, with a warning, for an empty, invalid or relative
    /// @p qmlSource, or an @p object or @p owner from another thread. An
    /// @p object with no QObject parent is adopted. When a non-null @p object
    /// or @p owner is destroyed, the entry is pruned on a queued turn. Until
    /// that turn runs, QML bindings on `headerObject` can briefly see null.
    bool addHeaderControl(const QString& moduleId, const QUrl& qmlSource, QObject* object = nullptr, int order = 0,
                          QObject* owner = nullptr);
    /// Remove header controls registered for @p moduleId (and matching @p owner
    /// when non-null).
    void removeHeaderControls(const QString& moduleId, const QObject* owner = nullptr);
    /// Remove every header control registered with @p owner.
    void removeHeaderControlsForOwner(const QObject* owner);
    [[nodiscard]] QList<HeaderControl> headerControls() const;
    [[nodiscard]] QVariantList headerControlsData() const;

    /// Register a configuration file owned by @p entry.ownerId so the settings
    /// shell can display each owner's config files and error banners.
    ///
    /// Returns false, with a warning, for an empty or control-character
    /// `ownerId`, a `filePath` that is not an absolute non-resource file path
    /// or contains control characters, or an @p owner living in another thread.
    /// Re-registering the same `(ownerId, filePath)` for the same owner updates
    /// the entry in place. When @p owner is destroyed, its entries are pruned
    /// on a queued turn.
    bool registerConfigFile(const ConfigFileEntry& entry, QObject* owner = nullptr);
    /// Update the error message for the config file matching (@p ownerId,
    /// @p filePath). Passing an empty @p error clears `hasError`. Returns true
    /// when a matching live entry was found, false otherwise.
    Q_INVOKABLE bool updateConfigFileError(const QString& ownerId, const QString& filePath, const QString& error);
    /// Remove config files registered for @p ownerId (and matching @p owner
    /// when non-null).
    void removeConfigFiles(const QString& ownerId, const QObject* owner = nullptr);
    /// Remove every config file registered with @p owner.
    void removeConfigFilesForOwner(const QObject* owner);
    /// Every live registered configuration file, ordered by `ownerId` then
    /// registration order.
    [[nodiscard]] QList<ConfigFileEntry> configFiles() const;
    /// QML-facing list of maps (`ownerId`, `ownerName`, `filePath`, `error`,
    /// `hasError`, `canOpen`) matching configFiles().
    [[nodiscard]] QVariantList configFilesData() const;

public Q_SLOTS:
    void applyAll();
    void discardAll();
    /// Reset the current page and the domains attached to it to their
    /// defaults. Refused, with a warning, while applyAllAsync() or
    /// discardAllAsync() is in flight.
    void resetCurrentPage();
    /// Discard the staged edits of the current page: its controller
    /// (PageController::discardPage) and each dirty domain attached to it
    /// (attachDomainToPage). The edits on the other pages, and on the pages
    /// under it, stay. It starts each discard and returns, like
    /// resetCurrentPage(). It has no completion signal. dirtyChanged and
    /// dirtyPagesChanged show the result. Refused, with a warning, while
    /// applyAllAsync() or discardAllAsync() is in flight.
    void discardCurrentPage();
    /// Async variant of applyAll — collects each dirty domain's
    /// applyResult signal and emits applyAllComplete(ok, errors) when
    /// all responses have landed. Chrome should prefer this over
    /// applyAll so a stuck D-Bus call doesn't freeze the GUI thread.
    /// Domains whose apply() is fully synchronous still emit
    /// applyResult immediately, so they complete on the same event-
    /// loop turn — the async path degenerates to "sync + one tail
    /// signal" for them.
    void applyAllAsync();
    /// Symmetric to applyAllAsync; emits discardAllComplete(ok, errors).
    void discardAllAsync();
    /// Force-reset the async-batch state machine to idle.
    /// Recovers from the (hopefully-impossible) case where a domain
    /// failed to emit applyResult/discardResult AND its destroyed()
    /// signal also never fired (e.g. an exception unwound past Qt's
    /// child-deletion). Emits the matching *Complete signal with
    /// ok=false so observers are notified. QML escape hatch.
    void forceResetAsyncState();

public:
    /// Async-batch timeout in milliseconds, DefaultAsyncBatchTimeoutMs by
    /// default: generous for D-Bus round trips but tight enough to surface
    /// a wedged backend instead of pinning the chrome's "Saving…" state
    /// indefinitely. Consumers that want faster feedback, or run longer
    /// migrations, can adjust it before the first applyAllAsync. Must be > 0.
    int asyncBatchTimeoutMs() const;
    void setAsyncBatchTimeoutMs(int ms);

Q_SIGNALS:
    void dirtyChanged();
    void currentPageIdChanged();
    /// Emitted when setCurrentPageId() gets the page that is already current,
    /// for example from a search result. A page that shows something else in
    /// place of its settings shows its settings again.
    void currentPageRequested();
    /// Emitted when canGoBack / canGoForward may have flipped (shared
    /// NOTIFY for both properties — they always change together or not
    /// at all from the QML binding system's perspective).
    void historyChanged();
    /// Emitted when the deep-link pending anchor is set or cleared. PageHost
    /// listens so an already-current page reveals immediately.
    void pendingAnchorChanged();
    /// Emitted on every applying-state transition (false→true at the
    /// start of applyAllAsync, true→false when the last applyResult
    /// has landed). UnsavedChangesFooter binds Save button text +
    /// enabled state to this.
    void applyingChanged();
    /// Symmetric to applyingChanged for discardAllAsync.
    void discardingChanged();
    /// Emitted exactly once per applyAllAsync invocation, when every
    /// dirty domain's applyResult has been received. `ok` is true iff
    /// every domain reported success. `errors` is a list of
    /// user-readable messages (one per failed domain). A domain that times
    /// out is named by its objectName when it has one, so give a domain a
    /// translated, human-readable objectName or none.
    void applyAllComplete(bool ok, const QStringList& errors);
    /// Symmetric to applyAllComplete for discardAllAsync.
    void discardAllComplete(bool ok, const QStringList& errors);
    /// The sections added to page @p pageId changed (notifyExtensionsChanged).
    void extensionsChanged(const QString& pageId);
    /// isPageDirty() and dirtyPageIds() can answer otherwise: a domain changed
    /// its dirty state, a domain or page was added, attached, bound or
    /// destroyed, or the visible set changed (a mode flip). Emitted once in the event loop for each such run of
    /// changes, so a batch that touches many domains costs one.
    void dirtyPagesChanged();
    /// notify() asked to show @p text.
    void notificationRequested(const QString& text);
    /// A module wrote files of its settings outside a save
    /// (notifyFilesWritten). A host whose program does not watch its files
    /// tells the program to read them, as after applyAllComplete.
    void filesWritten();
    void noticesChanged();
    void unsavedChangesMessageChanged();
    /// A page got, lost or changed its switch (setPageToggle).
    void pageTogglesChanged();
    void sidebarHeaderChanged();
    void headerControlsChanged();
    void configFilesChanged();

private Q_SLOTS:
    void onDomainDirtyChanged();
    void onTrackedDomainDestroyed();
    /// The mode gate. When the current page is no longer allowed
    /// (PageRegistry::pageAllowedInCurrentMode) after the visible set
    /// changed, move to allowedReplacementFor() it. The page left is not
    /// recorded in the back history, and a pending anchor stays only when
    /// the move lands on the counterpart.
    void leaveDisallowedPage();

private:
    /// The page that the mode gate sends the user to from @p id. It is the
    /// first page in this list that exists.
    /// 1. The counterpart (PageRegistry::Entry::counterpartId), when that
    ///    page is allowed.
    /// 2. The first visible page under the nearest allowed ancestor that has
    ///    one.
    /// 3. The first visible page of the sidebar.
    ///
    /// Empty when no page shows.
    [[nodiscard]] QString allowedReplacementFor(const QString& id) const;
    /// Emit dirtyPagesChanged once the event loop runs, once for all the
    /// changes until then.
    void scheduleDirtyPagesChanged();
    /// Whether the controller of @p entry, or a domain attached to its page,
    /// is dirty.
    [[nodiscard]] bool isEntryDirty(const PageRegistry::Entry& entry) const;
    /// The domains attached to the page @p pageId, and to each page that its
    /// controller covers (PageController::coveredPageIds), each once.
    [[nodiscard]] QList<QPointer<StagingDomain>> attachedDomains(const QString& pageId) const;
    /// Fill m_dirtyPageSet with each dirty page and its ancestors.
    void rebuildDirtyPageSet() const;
    /// Calculate unsavedChangesMessage() again, and emit
    /// unsavedChangesMessageChanged when it changed.
    void updateUnsavedChangesMessage();
    /// Drop what was destroyed, and announce it. Queued from destroyed(), so
    /// the QPointer of the object reads null when they run.
    void pruneNotices();
    void pruneUnsavedChangesMessages();
    void prunePageToggles();
    void pruneSidebarHeader();
    void pruneHeaderControls();
    void pruneConfigFiles();

    void trackDomain(StagingDomain* domain);
    void untrackDomain(StagingDomain* domain);
    /// Drop attachments whose domain is gone, and pages left with none.
    void pruneAttachments();
    void recomputeDirty();
    /// The body of recomputeDirty without the NOTIFY: compacts m_domains,
    /// folds every domain's isDirty() into m_dirty and returns whether
    /// m_dirty changed. The async completions fold before announcing the
    /// batch, so a completion handler reading `dirty` sees the result of
    /// the batch, and notify after it (see completeApplyIfDone).
    bool foldDirty();
    /// Helpers used by the async batches. Set the matching m_*Pending
    /// counter to N, hook a one-shot lambda per domain, then call
    /// apply()/discard(). When the counter reaches zero, the helper
    /// emits applyAllComplete / discardAllComplete and toggles the
    /// applying/discarding state back to false.
    void completeApplyIfDone();
    void completeDiscardIfDone();

    // All POD-like members default-initialized here for uniformity —
    // m_registry is created in the ctor's initializer list, parented to
    // `this`.
    PageRegistry* m_registry = nullptr;
    QList<QPointer<StagingDomain>> m_domains;
    QString m_currentPageId;
    /// Bumped every time m_currentPageId moves, so setCurrentPageId can tell
    /// that the navigation hook navigated on its own.
    quint64 m_navigationSerial = 0;
    NavigationHook m_navigationHook;
    QPointer<QObject> m_navigationHookOwner;
    /// Answers extensionsFor() while m_extensionProviderOwner is alive.
    ExtensionProvider m_extensionProvider;
    QPointer<QObject> m_extensionProviderOwner;
    /// Page id → the domains attached to it (attachDomainToPage), which count
    /// toward its dirty mark and reset with it.
    QHash<QString, QList<QPointer<StagingDomain>>> m_pageAttachments;
    /// leaveDisallowedPage() runs, and the visible set changed again under it.
    bool m_leavingDisallowedPage = false;
    bool m_disallowedPageRecheck = false;
    /// A dirtyPagesChanged is queued (scheduleDirtyPagesChanged).
    bool m_dirtyPagesChangedQueued = false;
    /// The pages that isPageDirty() calls dirty, which are each dirty page
    /// and its ancestors. Made again on the first read after
    /// scheduleDirtyPagesChanged() or the destruction of a tracked domain
    /// marks it out of date.
    mutable QSet<QString> m_dirtyPageSet;
    mutable bool m_dirtyPageSetValid = false;
    /// addNotice(), in order.
    QList<QPointer<Notice>> m_notices;
    /// addUnsavedChangesMessage(), in order, and the text they make now.
    QList<QPointer<Notice>> m_unsavedChangesMessages;
    QString m_unsavedChangesMessage;
    /// Page id → its switch (setPageToggle).
    QHash<QString, QPointer<PageToggle>> m_pageToggles;
    /// setSidebarHeader(). m_hasSidebarHeaderObject tells an object that was
    /// destroyed from none.
    QUrl m_sidebarHeaderSource;
    QPointer<QObject> m_sidebarHeaderObject;
    bool m_hasSidebarHeaderObject = false;
    // Back/forward navigation history (see canGoBack/goBack). The back
    // stack's last entry is the page goBack() lands on; symmetric for
    // the forward stack. m_navigatingHistory suppresses recording while
    // goBack/goForward drive setCurrentPageId, so history moves don't
    // re-record themselves.
    QStringList m_backHistory;
    QStringList m_forwardHistory;
    bool m_navigatingHistory = false;
    /// History depth cap — plenty for a settings session while bounding
    /// worst-case memory for a long-lived window.
    static constexpr int MaxHistoryEntries = 64;
    // Deep-link reveal latch (see setPendingAnchor). Transient; not page identity.
    QString m_pendingAnchor;
    QString m_pendingAnchorPage;
    bool m_dirty = false;
    // Set during applyAll / discardAll so each inner dirtyChanged →
    // recomputeDirty edge is suppressed; the outer transaction emits
    // a single recomputeDirty at the end. Eliminates the O(N²) walk
    // pattern audit-follow-up A15 flagged.
    bool m_inTransaction = false;
    // Re-entrancy guard for recomputeDirty. A subclass that emits
    // dirtyChanged from inside its isDirty() virtual would otherwise
    // recursively re-enter the QList::erase loop, undefined behavior.
    bool m_recomputingDirty = false;
    // Set when recomputeDirty is rejected by the re-entrancy guard;
    // the outer call replays the recompute via a queued invokeMethod
    // so a cascaded dirty edge isn't silently swallowed.
    bool m_recomputeDirtyPending = false;
    // Set when an async completion folded a dirty change before announcing
    // the batch; the completion emits dirtyChanged after its *Complete
    // signal unless a recomputeDirty in between already did.
    bool m_dirtyNotifyPending = false;

    // Async batch state. m_*Pending counts how many domains still
    // owe an applyResult / discardResult; m_*Errors collects user-
    // readable failure messages.
    int m_applyPending = 0;
    QStringList m_applyErrors;
    bool m_applying = false;
    int m_discardPending = 0;
    QStringList m_discardErrors;
    bool m_discarding = false;
    // Monotonic batch generation counters. Bumped at the start of each
    // *Async batch (and inside forceResetAsyncState) and captured by
    // every lambda the batch wires — the lambda bails out when its
    // captured generation no longer matches the live counter. Guards
    // against ALL stale-callback shapes:
    //   * a 60s timer firing after a previous batch completed and a
    //     new batch is now in flight
    //   * a per-domain applyResult/destroyed lambda from a re-entered
    //     batch decrementing the NEW batch's pending counter
    //   * an applyResult fired after forceResetAsyncState recovered a
    //     wedged batch (the stale lambdas are still wired but the
    //     generation has moved on)
    quint64 m_applyGeneration = 0;
    quint64 m_discardGeneration = 0;
    // Per-batch outstanding domain sets. A domain is in the set when
    // we still expect EXACTLY ONE more terminal signal (applyResult
    // OR destroyed) from it. The first to fire removes the domain;
    // the second is a no-op. Without this, a domain that emits
    // applyResult synchronously and is then destroyed later in the
    // batch would tick the pending counter TWICE (once per signal),
    // driving it negative and miscounting completion.
    //
    // Pointer-deref safety: the per-domain `destroyed` lambda removes
    // the dying pointer from this set BEFORE the destructor returns,
    // and the batch-timeout handler (the only other consumer that
    // dereferences these pointers to read `objectName()`) walks the
    // set only AFTER all live entries have been processed — by which
    // point the set contains only pointers to still-live domains.
    // No dangling deref is reachable along the documented call paths,
    // but callers that introduce a new consumer of these pointers
    // MUST honor the same single-threaded "remove-before-destroy"
    // discipline.
    QSet<StagingDomain*> m_applyOutstanding;
    QSet<StagingDomain*> m_discardOutstanding;
    // Per-batch connection handles for the applyResult / destroyed
    // (apply path) and discardResult / destroyed (discard path) lambdas.
    // Cleared and disconnected at terminal emit in completeApplyIfDone /
    // completeDiscardIfDone so dead lambdas don't accumulate on domains
    // that completed this batch but never participate in subsequent
    // batches. Qt::SingleShotConnection self-disconnects only on actual
    // fire; the destroyed() lambda for a long-lived domain would
    // otherwise stay wired across every batch's lifetime.
    QList<QMetaObject::Connection> m_applyConnections;
    QList<QMetaObject::Connection> m_discardConnections;
    /// Hard-cap on how long an async batch waits for terminal result
    /// signals before synthesising a failure entry per still-pending
    /// domain. See asyncBatchTimeoutMs() / setAsyncBatchTimeoutMs() for
    /// consumer-facing tuning.
    static constexpr int DefaultAsyncBatchTimeoutMs = 60'000;
    int m_asyncBatchTimeoutMs = DefaultAsyncBatchTimeoutMs;
    struct HeaderControlEntry
    {
        QString moduleId;
        QUrl qmlSource;
        QPointer<QObject> object;
        bool hasObject = false;
        int order = 0;
        QPointer<QObject> owner;
        bool hasOwner = false;
        quint64 sequence = 0;
    };
    QList<HeaderControlEntry> m_headerControls;
    quint64 m_headerControlSequence = 0;
    struct ConfigFileRecord
    {
        ConfigFileEntry entry;
        QPointer<QObject> owner;
        bool hasOwner = false;
        quint64 sequence = 0;
    };
    QList<ConfigFileRecord> m_configFiles;
    quint64 m_configFileSequence = 0;
};

} // namespace PhosphorControl
