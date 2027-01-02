// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ApplicationController.h"

#include "modulemetadatakeys_p.h"

#include "PhosphorControl/PageController.h"
#include "PhosphorControl/PageRegistry.h"
#include "PhosphorControl/StagingDomain.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJSEngine>
#include <QScopeGuard>
#include <QScopedValueRollback>

#include <algorithm>
#include <utility>

namespace PhosphorControl {

ApplicationController::ApplicationController(QObject* parent)
    : QObject(parent)
    , m_registry(new PageRegistry(this))
{
    // canGoBack/canGoForward are computed from the tier, not just from stack
    // emptiness, so a mode flip (or a per-entry restamp) can change them
    // without any navigation happening. Nothing else re-evaluates them, which
    // would leave the chrome's Back/Forward `enabled` bindings frozen at their
    // pre-flip value.
    //
    // Unconditional emit, matching this signal's documented "may have flipped"
    // contract: it is the NOTIFY for two COMPUTED properties, so a redundant
    // emit costs one binding re-evaluation rather than asserting a change that
    // did not happen. The navigation paths that CAN cheaply diff before/after
    // still do (setCurrentPageId, stepHistory).
    connect(m_registry, &PageRegistry::visibleSetChanged, this, &ApplicationController::historyChanged);
    // The mode gate: a mode flip or a page hidden can take the current page
    // away, and the page host would keep showing a page the sidebar no longer
    // has.
    connect(m_registry, &PageRegistry::visibleSetChanged, this, &ApplicationController::leaveDisallowedPage);
    // A mode flip can change the pages that a page covers
    // (PageController::coveredPageIds), and with them its dirty mark.
    connect(m_registry, &PageRegistry::visibleSetChanged, this, &ApplicationController::scheduleDirtyPagesChanged);
}

QString ApplicationController::allowedReplacementFor(const QString& id) const
{
    const QString counterpart = m_registry->entry(id).counterpartId;
    if (!counterpart.isEmpty() && counterpart != id && m_registry->hasPage(counterpart)
        && m_registry->pageAllowedInCurrentMode(counterpart)) {
        return counterpart;
    }
    // The nearest ancestor that still shows, and the first page under it.
    // One whose pages are all hidden gives way to the next one up.
    const QStringList chain = parentChainFor(id);
    for (auto it = chain.crbegin(); it != chain.crend(); ++it) {
        if (!m_registry->pageAllowedInCurrentMode(*it)) {
            continue;
        }
        const QString leaf = m_registry->firstVisibleLeafId(*it);
        if (!leaf.isEmpty()) {
            return leaf;
        }
    }
    return m_registry->firstVisibleLeafId(QString());
}

void ApplicationController::leaveDisallowedPage()
{
    if (m_leavingDisallowedPage) {
        // A navigation below changed the visible set again. Checked once more
        // when it returns.
        m_disallowedPageRecheck = true;
        return;
    }
    const QScopedValueRollback<bool> leaving(m_leavingDisallowedPage, true);
    // A few rounds at most: each one lands on an allowed page, unless what
    // the landing ran (a module that loads) hid that page too.
    for (int round = 0; round < 4; ++round) {
        m_disallowedPageRecheck = false;
        const QString current = m_currentPageId;
        if (current.isEmpty() || !m_registry->hasPage(current) || m_registry->pageAllowedInCurrentMode(current)) {
            return;
        }
        const QString target = allowedReplacementFor(current);
        if (target.isEmpty() || target == current) {
            return;
        }
        // A deep-link anchor for the page that went still means something on
        // its counterpart, which shows the same settings in the other mode.
        // Anywhere else it names nothing, and setCurrentPageId drops it.
        if (!m_pendingAnchor.isEmpty() && m_pendingAnchorPage == current
            && target == m_registry->entry(current).counterpartId) {
            m_pendingAnchorPage = target;
        }
        // Not an ordinary navigation: the page that went is not recorded, since
        // the user could not go back to it, and the forward trail stays.
        // setCurrentPageId does not compare the history flags during the
        // move, so they are compared here, as stepHistory does.
        const bool couldGoBack = canGoBack();
        const bool couldGoForward = canGoForward();
        {
            const QScopedValueRollback<bool> history(m_navigatingHistory, true);
            setCurrentPageId(target);
        }
        if (canGoBack() != couldGoBack || canGoForward() != couldGoForward) {
            Q_EMIT historyChanged();
        }
        if (!m_disallowedPageRecheck) {
            return;
        }
    }
}

ApplicationController::~ApplicationController() = default;

PageRegistry* ApplicationController::registry() const
{
    return m_registry;
}

bool ApplicationController::isDirty() const
{
    return m_dirty;
}

bool ApplicationController::isApplying() const
{
    return m_applying;
}

bool ApplicationController::isDiscarding() const
{
    return m_discarding;
}

QString ApplicationController::currentPageId() const
{
    return m_currentPageId;
}

void ApplicationController::setCurrentPageId(const QString& requestedId)
{
    // A copy, not the caller's reference: callers pass their own members
    // (the settings app passes its active-page field), and the navigation
    // hook below runs arbitrary code that may change them.
    const QString id = requestedId;
    if (m_currentPageId == id) {
        if (!id.isEmpty()) {
            Q_EMIT currentPageRequested();
        }
        return;
    }
    if (!id.isEmpty() && !m_registry->hasPage(id)) {
        qWarning() << "ApplicationController::setCurrentPageId: unknown page" << id;
        return;
    }
    // The hook can load the module of the page, which can omit the page it
    // was asked for. The visible set then changed before the page became
    // current, so the mode gate below runs once more when it has.
    bool hiddenByHook = false;
    if (!id.isEmpty() && m_navigationHook && m_navigationHookOwner) {
        const bool allowedBefore = m_registry->pageAllowedInCurrentMode(id);
        const quint64 serial = m_navigationSerial;
        m_navigationHook(id);
        // The hook, or a slot it reached (a module-failed handler routing to
        // an error page), navigated on its own. That navigation is the newer
        // intent and has already recorded its history; finishing this one
        // would overwrite it and push a stale page onto the back stack.
        if (m_navigationSerial != serial) {
            return;
        }
        hiddenByHook = allowedBefore && !m_registry->pageAllowedInCurrentMode(id);
    }
    // Record ordinary navigation in the back/forward history: push the
    // page being left and drop the forward trail (browser model). Moves
    // driven by goBack/goForward manage the stacks themselves and set
    // m_navigatingHistory to skip this. The startup transition (empty →
    // first page) records nothing — there is no page to go back to.
    // Computed only when they will be read. Each is an any_of over up to
    // MaxHistoryEntries entries with an ancestor-chain resolve apiece, and
    // during a history step the diff below is suppressed, so computing them
    // there would be two full scans thrown away per step. Captured BEFORE the
    // stacks are mutated and before m_currentPageId moves, since canGoBack
    // depends on both.
    bool couldGoBack = false;
    bool couldGoForward = false;
    if (!m_navigatingHistory) {
        couldGoBack = canGoBack();
        couldGoForward = canGoForward();
        if (!m_currentPageId.isEmpty()) {
            m_backHistory.append(m_currentPageId);
            if (m_backHistory.size() > MaxHistoryEntries) {
                m_backHistory.removeFirst();
            }
        }
        m_forwardHistory.clear();
    }
    m_currentPageId = id;
    ++m_navigationSerial;
    // Suppressed during a history step: stepHistory brackets the whole move
    // with its own before/after diff, and canGoBack now depends on
    // m_currentPageId, so letting this one fire too would double-emit.
    if (!m_navigatingHistory && (canGoBack() != couldGoBack || canGoForward() != couldGoForward)) {
        Q_EMIT historyChanged();
    }
    // Discard a stale deep-link reveal anchor when navigation moves to a
    // different page than the one it targeted (discard-on-navigate-away).
    if (!m_pendingAnchor.isEmpty() && m_pendingAnchorPage != m_currentPageId) {
        m_pendingAnchor.clear();
        m_pendingAnchorPage.clear();
        Q_EMIT pendingAnchorChanged();
    }
    Q_EMIT currentPageIdChanged();
    if (hiddenByHook && m_currentPageId == id) {
        leaveDisallowedPage();
    }
}

void ApplicationController::setPendingAnchor(const QString& pageId, const QString& anchor)
{
    if (pageId.isEmpty() || anchor.isEmpty()) {
        return;
    }
    // Arming the latch for a page that does not exist leaves a request no
    // takePendingAnchor can ever match, and the resulting silence is
    // indistinguishable from "the page had no such anchor". A deep link naming
    // a page that was renamed or never registered is a caller bug; say so here
    // rather than degrade quietly, matching setCurrentPageId's unknown-page
    // warning.
    if (!m_registry->hasPage(pageId)) {
        qWarning() << "ApplicationController::setPendingAnchor: no registered page" << pageId
                   << "— dropping deep-link anchor" << anchor;
        return;
    }
    m_pendingAnchorPage = pageId;
    m_pendingAnchor = anchor;
    // Unconditional emit, deliberately against the emit-on-change rule:
    // this is a consume-once latch, not a value. Re-arming the SAME deep
    // link must re-fire PageHost's reveal, which a changed-guard would
    // swallow.
    Q_EMIT pendingAnchorChanged();
}

QString ApplicationController::takePendingAnchor(const QString& pageId)
{
    if (m_pendingAnchor.isEmpty() || m_pendingAnchorPage != pageId) {
        return QString();
    }
    const QString anchor = m_pendingAnchor;
    m_pendingAnchor.clear();
    m_pendingAnchorPage.clear();
    // No pendingAnchorChanged emit: the caller has the value and is acting on
    // it; re-emitting would only trigger further no-op takes.
    return anchor;
}

void ApplicationController::registerPage(PageController* page, const QString& parentId, const QString& title,
                                         const QUrl& qmlSource, const QString& iconSource, bool isCollapsible,
                                         bool hasDividerAfter, PageRegistry::PageVisibility visibility,
                                         const QString& counterpartId)
{
    if (!page) {
        qWarning() << "ApplicationController::registerPage: null page";
        return;
    }
    // Probe thread affinity BEFORE the registry accepts the entry and
    // BEFORE setParent. Cross-thread tracking would later be refused
    // by trackDomain, leaving the registry holding a page whose
    // parent + dirty-tracking are out of sync. Surface the failure
    // here so the caller sees a single rejection point.
    if (page->thread() != this->thread()) {
        qWarning() << "ApplicationController::registerPage: cross-thread page refused (controller in thread"
                   << this->thread() << ", page in thread" << page->thread() << ")";
        return;
    }

    PageRegistry::Entry entry;
    entry.id = page->id();
    entry.parentId = parentId;
    entry.title = title;
    entry.iconSource = iconSource;
    entry.qmlSource = qmlSource;
    entry.controller = page;
    entry.isCollapsible = isCollapsible;
    entry.hasDividerAfter = hasDividerAfter;
    entry.visibility = visibility;
    entry.counterpartId = counterpartId;
    // Reparent ONLY when registration is accepted — otherwise a
    // caller who built a null-parented page and held it on the
    // stack/heap would lose ownership to us on rejection (empty id,
    // duplicate, unknown parent) and we'd destroy the page when this
    // controller dies. Symmetric for registerDomain below.
    if (!m_registry->registerPage(std::move(entry))) {
        return;
    }
    if (!page->parent()) {
        page->setParent(this);
    }

    trackDomain(page);
    // A controller that was tracked already gives this page a dirty state
    // that the cached set does not hold yet.
    scheduleDirtyPagesChanged();
}

bool ApplicationController::bindPage(const QString& id, PageController* controller, const QUrl& qmlSource)
{
    if (!controller) {
        qWarning() << "ApplicationController::bindPage: null controller for" << id;
        return false;
    }
    if (controller->thread() != this->thread()) {
        qWarning() << "ApplicationController::bindPage: cross-thread controller refused for" << id;
        return false;
    }
    // Guarded: the bind announces pageBound, and the untrack below recomputes
    // dirty through every domain's isDirty(), both of which run code that
    // could delete either controller.
    const QPointer<PageController> previous = m_registry->controller(id);
    const QPointer<PageController> bound = controller;
    if (!m_registry->bindPage(id, controller, qmlSource)) {
        return false;
    }
    if (previous && previous != bound) {
        // It no longer has a page. Left tracked, a dirty one would keep the
        // global flag set with no page to show for it, and applyAll would
        // still apply it.
        untrackDomain(previous.data());
    }
    if (bound && !m_domains.contains(QPointer<StagingDomain>(bound.data()))) {
        registerDomain(bound.data());
    }
    // The page now answers through its new controller, which can be a domain
    // that was tracked already, so the cached set is out of date. A rebind of
    // the same controller changes no dirty state.
    if (previous != bound) {
        scheduleDirtyPagesChanged();
    }
    return true;
}

bool ApplicationController::setNavigationHook(QObject* owner, NavigationHook hook)
{
    if (!owner) {
        qWarning() << "ApplicationController::setNavigationHook: refused a hook with no owner";
        return false;
    }
    if (m_navigationHookOwner && m_navigationHookOwner != owner) {
        qWarning() << "ApplicationController::setNavigationHook: refused, the hook is already held by"
                   << m_navigationHookOwner.data();
        return false;
    }
    m_navigationHookOwner = owner;
    m_navigationHook = std::move(hook);
    return true;
}

void ApplicationController::attachDomainToPage(StagingDomain* domain, const QString& pageId)
{
    if (!domain || !m_registry->hasPage(pageId)) {
        qWarning() << "ApplicationController::attachDomainToPage: null domain or unknown page" << pageId;
        return;
    }
    // An untracked domain is never applied or discarded, so a page dirty
    // through it could never be cleaned. untrackDomain also drops the
    // attachment, which keeps the two in step.
    if (!isTrackedDomain(domain)) {
        qWarning() << "ApplicationController::attachDomainToPage: domain is not registered, page" << pageId;
        return;
    }
    QList<QPointer<StagingDomain>>& attached = m_pageAttachments[pageId];
    if (!attached.contains(QPointer<StagingDomain>(domain))) {
        attached.append(domain);
        scheduleDirtyPagesChanged();
    }
}

QVariantList ApplicationController::extensionsFor(const QString& pageId, const QString& slot) const
{
    return m_extensionProvider && m_extensionProviderOwner ? m_extensionProvider(pageId, slot) : QVariantList();
}

bool ApplicationController::setExtensionProvider(QObject* owner, ExtensionProvider provider)
{
    if (!owner) {
        qWarning() << "ApplicationController::setExtensionProvider: refused a provider with no owner";
        return false;
    }
    if (m_extensionProviderOwner && m_extensionProviderOwner != owner) {
        qWarning() << "ApplicationController::setExtensionProvider: refused, the provider is already held by"
                   << m_extensionProviderOwner.data();
        return false;
    }
    m_extensionProviderOwner = owner;
    m_extensionProvider = std::move(provider);
    return true;
}

void ApplicationController::clearExtensionProvider(const QObject* owner)
{
    if (!owner || m_extensionProviderOwner.data() != owner) {
        return;
    }
    m_extensionProviderOwner.clear();
    m_extensionProvider = nullptr;
}

void ApplicationController::notifyExtensionsChanged(const QString& pageId)
{
    Q_EMIT extensionsChanged(pageId);
}

void ApplicationController::clearNavigationHook(const QObject* owner)
{
    if (!owner || m_navigationHookOwner.data() != owner) {
        return;
    }
    m_navigationHookOwner.clear();
    m_navigationHook = nullptr;
}

bool ApplicationController::isTrackedDomain(const StagingDomain* domain) const
{
    return domain && std::any_of(m_domains.cbegin(), m_domains.cend(), [domain](const QPointer<StagingDomain>& d) {
               return d.data() == domain;
           });
}

bool ApplicationController::registerDomain(StagingDomain* domain)
{
    if (!domain) {
        qWarning() << "ApplicationController::registerDomain: null domain";
        return false;
    }
    // Probe thread affinity BEFORE setParent / trackDomain — same
    // rationale as registerPage above. trackDomain would refuse the
    // domain later anyway, but failing here keeps registration
    // atomic: either every side effect (reparent, m_domains insert,
    // dirty wiring) lands, or none does.
    if (domain->thread() != this->thread()) {
        qWarning() << "ApplicationController::registerDomain: cross-thread domain refused (controller in thread"
                   << this->thread() << ", domain in thread" << domain->thread() << ")";
        return false;
    }
    // No PageRegistry-side validation gate for headless domains — but
    // trackDomain refuses duplicates with a warning. Only reparent if
    // tracking actually accepted the domain (i.e. it wasn't already
    // in m_domains). Pre-trackDomain check mirrors trackDomain's
    // duplicate guard exactly.
    if (m_domains.contains(QPointer<StagingDomain>(domain))) {
        trackDomain(domain); // warns about the duplicate
        return false;
    }
    // Adopted before tracking: trackDomain recomputes dirty through every
    // other domain's isDirty(), code that could delete this one.
    if (!domain->parent()) {
        domain->setParent(this);
    }
    trackDomain(domain);
    return true;
}

// NOTE: applyAll is the LEGACY sync slot. It drives each dirty domain's
// apply() inline and discards the applyResult signal — failures must be
// surfaced by the domain via its own `isDirty()` (kept true on failure)
// so the global dirty flag holds and the user can retry. Modern callers
// should prefer applyAllAsync(), which collects every applyResult into a
// single applyAllComplete(ok, errors) terminal signal. The sync entry
// point exists for QML callers that don't bind a Q_INVOKABLE result
// signal.
void ApplicationController::applyAll()
{
    // Refuse the sync entry point while the async batch is in flight
    // — mixing the two paths drives nested m_inTransaction toggles
    // and lets the trailing recomputeDirty observe mid-batch state.
    // Chrome always uses applyAllAsync; this guard pins the contract
    // for stray legacy callers.
    if (m_applying) {
        qWarning() << "ApplicationController::applyAll: refused — applyAllAsync already in flight";
        return;
    }
    if (m_discarding) {
        // Mutually exclusive with the discard batch: both paths flip
        // m_inTransaction and clobber each other's recomputeDirty
        // suppression window, and a domain told to apply AND discard
        // concurrently would land in an inconsistent state.
        qWarning() << "ApplicationController::applyAll: refused — discardAllAsync already in flight";
        return;
    }
    // Best-effort, no rollback: runs `apply()` on every dirty domain in
    // registration order. If domain N throws or fails internally,
    // domains 1..N-1 stay applied and N+1..M get their normal apply
    // call. StagingDomain::apply has a `void` return, so a domain that
    // wants to surface a partial-failure must do so via its own
    // signaling, for example by keeping `isDirty()` true on failure, so
    // the global dirty flag remains set and the user can retry.
    //
    // Snapshot m_domains before iterating: each domain->apply() fires
    // dirtyChanged synchronously, which routes through onDomainDirtyChanged
    // into recomputeDirty(), which may erase null entries from m_domains.
    // Iterating the live list would invalidate the outer iterators.
    //
    // m_inTransaction suppresses the inner per-domain recomputeDirty
    // walks so the transaction is O(N) instead of O(N²).
    // The trailing recomputeDirty() with the flag cleared emits the
    // single net dirtyChanged for the whole batch.
    const QList<QPointer<StagingDomain>> snapshot = m_domains;
    m_inTransaction = true;
    {
        // Scope-guarded: a throwing apply() would otherwise leave the flag
        // set for this object's lifetime, and onDomainDirtyChanged would
        // swallow every later dirty edge.
        const auto transaction = qScopeGuard([this]() {
            m_inTransaction = false;
        });
        for (const auto& domain : snapshot) {
            if (domain && domain->isDirty()) {
                domain->apply();
            }
        }
    }
    recomputeDirty();
}

// NOTE: discardAll is the LEGACY sync slot — see applyAll above for the
// rationale. Discards each dirty domain's discardResult signal; callers
// that want a terminal completion signal should use discardAllAsync().
void ApplicationController::discardAll()
{
    if (m_discarding) {
        qWarning() << "ApplicationController::discardAll: refused — discardAllAsync already in flight";
        return;
    }
    if (m_applying) {
        // Symmetric to the cross-guard in applyAll — see comment there.
        qWarning() << "ApplicationController::discardAll: refused — applyAllAsync already in flight";
        return;
    }
    // Same best-effort semantics as applyAll() — see above.
    // Same iterator-invalidation rationale for the snapshot + the same
    // m_inTransaction batching to avoid O(N²) dirty recomputation.
    const QList<QPointer<StagingDomain>> snapshot = m_domains;
    m_inTransaction = true;
    {
        // Scope-guarded for the same reason as applyAll.
        const auto transaction = qScopeGuard([this]() {
            m_inTransaction = false;
        });
        for (const auto& domain : snapshot) {
            if (domain && domain->isDirty()) {
                domain->discard();
            }
        }
    }
    recomputeDirty();
}

// NOTE: applyAllAsync / discardAllAsync / completeApplyIfDone /
// completeDiscardIfDone / forceResetAsyncState / asyncBatchTimeoutMs
// (READ/WRITE) live in applicationcontroller_async.cpp — same class,
// separate TU.

void ApplicationController::resetCurrentPage()
{
    // NOTE: this is a sync, best-effort entry point. A page whose
    // resetToDefaults() implementation does asynchronous work (e.g.
    // D-Bus round-trip to fetch factory values) will return before
    // the reset actually completes — the contract is "fire and
    // forget" with no terminal signal. A future resetCurrentPageAsync
    // (Q_INVOKABLE returning via a resetComplete signal) is reserved
    // for the first consumer that needs to observe completion;
    // current callers (chrome footer button) treat reset as best-effort
    // and rely on dirtyChanged to reflect the eventual outcome.
    // A batch in flight owns the domains until it ends, as in discardAll().
    if (m_discarding || m_applying) {
        qWarning() << "ApplicationController::resetCurrentPage: refused, an apply or a discard of all pages is in "
                      "flight";
        return;
    }
    // Read once: the page's reset emits dirtyChanged, and a handler of that
    // could navigate before the attached domains below are reached.
    const QString pageId = m_currentPageId;
    if (pageId.isEmpty()) {
        return;
    }
    if (auto* page = m_registry->controller(pageId)) {
        page->resetToDefaults();
    }
    // Sections other modules add to the page reset with it.
    const QList<QPointer<StagingDomain>> attached = attachedDomains(pageId);
    for (const QPointer<StagingDomain>& domain : attached) {
        if (domain) {
            domain->resetToDefaults();
        }
    }
}

void ApplicationController::discardCurrentPage()
{
    // A batch in flight owns the domains until it ends, as in discardAll().
    if (m_discarding || m_applying) {
        qWarning() << "ApplicationController::discardCurrentPage: refused, an apply or a discard of all pages is in "
                      "flight";
        return;
    }
    // Read once: a discard emits dirtyChanged, and a handler of that could
    // navigate before the attached domains below are reached.
    const QString pageId = m_currentPageId;
    if (pageId.isEmpty()) {
        return;
    }
    if (auto* page = m_registry->controller(pageId); page != nullptr && page->isDirty()) {
        page->discardPage();
    }
    // Sections other modules add to the page discard with it.
    const QList<QPointer<StagingDomain>> attached = attachedDomains(pageId);
    for (const QPointer<StagingDomain>& domain : attached) {
        if (domain && domain->isDirty()) {
            domain->discard();
        }
    }
}

namespace {
// Collects the navigable (qmlSource set) page ids in the order the sidebar
// draws the tree and locates the current page's index inside it. Tree order,
// not registration order: a host that registers pages out of tree order
// (ModuleHost places a module after the modules it depends on) would
// otherwise send next/previous somewhere other than the next row. Returns
// `currentIdx = -1` when the current page id is empty / not in the
// navigable set — the caller decides how to wrap.
struct NavigableState
{
    QStringList ids;
    // qsizetype, matching QStringList::size(): the index is assigned straight
    // from ids.size() and compared against it, and PageRegistry's own index
    // map made the same choice to keep the narrowing out of the build.
    qsizetype currentIdx = -1;
};

NavigableState collectNavigable(const PageRegistry* registry, const QString& currentPageId)
{
    NavigableState out;
    // Pointers into the registry, so no Entry is copied; this runs on every
    // gotoNextPage / gotoPreviousPage and only reads.
    for (const PageRegistry::Entry* entry : registry->pagesInTreeOrder()) {
        const PageRegistry::Entry& e = *entry;
        if (e.qmlSource.isEmpty()) {
            continue;
        }
        // Keyboard next/prev must honor the same simple/advanced filter
        // as the sidebar — otherwise it walks onto pages the rail hides.
        // The current page is kept even if filtered (a transient state
        // during a mode flip) so the cursor position stays meaningful.
        if (!registry->pageAllowedInCurrentMode(e.id) && e.id != currentPageId) {
            continue;
        }
        if (e.id == currentPageId) {
            out.currentIdx = out.ids.size();
        }
        out.ids.append(e.id);
    }
    return out;
}
} // namespace

QString ApplicationController::gotoPreviousPage()
{
    const auto state = collectNavigable(m_registry, m_currentPageId);
    if (state.ids.isEmpty() || (state.ids.size() == 1 && state.currentIdx == 0)) {
        return QString();
    }
    const qsizetype next = state.currentIdx <= 0 ? state.ids.size() - 1 : state.currentIdx - 1;
    setCurrentPageId(state.ids.at(next));
    // Report where we LANDED, not what we asked for. setCurrentPageId can be
    // re-entered during its own currentPageIdChanged emit (the app's bridge
    // calls setActivePage, whose mode gate may redirect and snap this back), so
    // on unwind m_currentPageId can differ from the request. Callers use the
    // return value to sync their own state — making that true by construction
    // beats relying on the two predicates agreeing.
    return m_currentPageId;
}

QString ApplicationController::gotoNextPage()
{
    const auto state = collectNavigable(m_registry, m_currentPageId);
    if (state.ids.isEmpty() || (state.ids.size() == 1 && state.currentIdx == 0)) {
        return QString();
    }
    const qsizetype next = state.currentIdx < 0 || state.currentIdx == state.ids.size() - 1 ? 0 : state.currentIdx + 1;
    setCurrentPageId(state.ids.at(next));
    // Landed, not requested — see gotoPreviousPage.
    return m_currentPageId;
}

bool ApplicationController::isUsableHistoryEntry(const QString& id) const
{
    // The COMPLETE predicate stepHistory skips on, current-page clause
    // included. An ordinary revisit (A → B → A) leaves the current page on the
    // back stack, so omitting that clause let canGoBack() report true while
    // goBack() drained the stack and returned empty — the dead Back button and
    // swallowed Alt+Left this pair exists to prevent.
    //
    // Including it makes canGoBack depend on m_currentPageId, which would let
    // setCurrentPageId's own before/after diff fire a second historyChanged
    // from inside stepHistory. That is why setCurrentPageId suppresses its
    // diff-emit while m_navigatingHistory is set: stepHistory's outer diff
    // already brackets the whole step (both stacks are mutated before it
    // navigates), so one emit per step is both correct and sufficient.
    return id != m_currentPageId && m_registry->hasPage(id) && m_registry->pageAllowedInCurrentMode(id);
}

bool ApplicationController::canGoBack() const
{
    // Answers "will goBack() actually move", not "is the stack non-empty".
    // stepHistory skips entries that are the current page or hidden by the
    // current tier, so a bare emptiness check disagrees with it whenever EVERY entry is
    // hidden — reachable by visiting only advanced pages, then entering simple
    // mode. Two things break on that divergence, both in the chrome: the Back
    // button renders enabled and does nothing when clicked, and
    // Keys.onShortcutOverride claims Alt+Left on this flag, so the key is
    // consumed out of the shortcut map and then swallowed by a goBack() that
    // returns empty. That is precisely the "only claim a key when the direction
    // has somewhere to go" contract the chrome documents.
    return std::any_of(m_backHistory.cbegin(), m_backHistory.cend(), [this](const QString& id) {
        return isUsableHistoryEntry(id);
    });
}

bool ApplicationController::canGoForward() const
{
    // Symmetric with canGoBack — same predicate, same rationale.
    return std::any_of(m_forwardHistory.cbegin(), m_forwardHistory.cend(), [this](const QString& id) {
        return isUsableHistoryEntry(id);
    });
}

// One step along the recorded trail: pop the newest entry from @p from, push
// the page being left onto @p to, and navigate. goBack and goForward differ
// only in which stack is which. The skip predicate is isUsableHistoryEntry,
// shared with canGoBack/canGoForward so the capability flags cannot promise a
// move this loop then declines to make.
QString ApplicationController::stepHistory(QStringList& from, QStringList& to)
{
    const bool couldGoBack = canGoBack();
    const bool couldGoForward = canGoForward();
    QString landed;
    while (!from.isEmpty()) {
        const QString target = from.takeLast();
        // Drop stale entries: the entry is the current page (an ordinary
        // revisit A → B → A leaves A on the back stack), or the entry is
        // hidden by the current simple/advanced tier. Pages are never
        // unregistered, so the hasPage clause in isUsableHistoryEntry only
        // guards against a recorded id the registry never knew.
        //
        // The tier check is about landing somewhere honest, NOT about
        // stack integrity: an app mode gate reacting to
        // currentPageIdChanged runs NESTED inside the setCurrentPageId
        // below, i.e. still inside the m_navigatingHistory window, so its
        // redirect is correctly suppressed from re-recording. What breaks
        // without this clause is the user-visible contract — the step would
        // return the hidden id it "went to" while the gate silently bounced
        // the user to a third page, so the button appears to teleport and
        // the returned id no longer matches currentPageId.
        if (!isUsableHistoryEntry(target)) {
            continue;
        }
        if (!m_currentPageId.isEmpty()) {
            to.append(m_currentPageId);
        }
        // m_navigatingHistory suppresses the recording branch in
        // setCurrentPageId — a history move must not push onto the origin
        // stack again or clear the trail it just extended.
        // Scope-guarded: setCurrentPageId synchronously emits
        // currentPageIdChanged into app code that may redirect (see the notes
        // above). If that throws, a bare reset would never run and the flag
        // would latch true for this object's lifetime — every later navigation
        // silently stops recording, leaving a permanently dead Back button with
        // no diagnostic. recomputeDirty in this TU guards the same hazard.
        m_navigatingHistory = true;
        auto navGuard = qScopeGuard([this]() {
            m_navigatingHistory = false;
        });
        setCurrentPageId(target);
        // Read back rather than assuming `target`: setCurrentPageId can be
        // re-entered during its own emit and redirected by the app's mode gate.
        landed = m_currentPageId;
        break;
    }
    if (canGoBack() != couldGoBack || canGoForward() != couldGoForward) {
        Q_EMIT historyChanged();
    }
    return landed;
}

QString ApplicationController::goBack()
{
    return stepHistory(m_backHistory, m_forwardHistory);
}

QString ApplicationController::goForward()
{
    return stepHistory(m_forwardHistory, m_backHistory);
}

bool ApplicationController::isEntryDirty(const PageRegistry::Entry& entry) const
{
    // Reading entry.controller directly: the entry already holds the
    // QPointer, so controller(entry.id) would be a second hash lookup for a
    // pointer in hand.
    const PageController* ctrl = entry.controller.data();
    if (ctrl != nullptr && ctrl->isDirty()) {
        return true;
    }
    // A section another module adds to the page makes it dirty too, and so
    // does a headless domain attached to it or to a page that it covers.
    // The walk needs no list and no dedupe: one dirty domain is enough.
    const auto anyDirty = [this](const QString& pageId) {
        const auto it = m_pageAttachments.constFind(pageId);
        return it != m_pageAttachments.cend()
            && std::any_of(it->cbegin(), it->cend(), [](const QPointer<StagingDomain>& d) {
                   return d && d->isDirty();
               });
    };
    if (anyDirty(entry.id)) {
        return true;
    }
    if (ctrl == nullptr) {
        return false;
    }
    const QStringList covered = ctrl->coveredPageIds();
    return std::any_of(covered.cbegin(), covered.cend(), [&](const QString& id) {
        return id != entry.id && anyDirty(id);
    });
}

QList<QPointer<StagingDomain>> ApplicationController::attachedDomains(const QString& pageId) const
{
    QList<QPointer<StagingDomain>> domains = m_pageAttachments.value(pageId);
    const PageController* page = m_registry->controller(pageId);
    if (page == nullptr) {
        return domains;
    }
    for (const QString& covered : page->coveredPageIds()) {
        if (covered == pageId) {
            continue;
        }
        for (const QPointer<StagingDomain>& domain : m_pageAttachments.value(covered)) {
            if (domain && !domains.contains(domain)) {
                domains.append(domain);
            }
        }
    }
    return domains;
}

QStringList ApplicationController::dirtyPageIds() const
{
    QStringList ids;
    for (const PageRegistry::Entry& entry : m_registry->allPagesRef()) {
        if (isEntryDirty(entry)) {
            ids.append(entry.id);
        }
    }
    return ids;
}

bool ApplicationController::isPageDirty(const QString& id) const
{
    if (id.isEmpty() || !m_registry->hasPage(id)) {
        return false;
    }
    // The sidebar asks once for each row on each dirtyPagesChanged, so the
    // walk over every page runs once for all of them.
    if (!m_dirtyPageSetValid) {
        rebuildDirtyPageSet();
    }
    return m_dirtyPageSet.contains(id);
}

bool ApplicationController::canResetPage(const QString& id) const
{
    if (id.isEmpty() || !m_registry->hasPage(id)) {
        return false;
    }
    if (const PageController* page = m_registry->controller(id); page != nullptr && page->supportsReset()) {
        return true;
    }
    const QList<QPointer<StagingDomain>> attached = attachedDomains(id);
    return std::any_of(attached.cbegin(), attached.cend(), [](const QPointer<StagingDomain>& domain) {
        return domain && domain->supportsReset();
    });
}

bool ApplicationController::isPageOwnDirty(const QString& id) const
{
    if (id.isEmpty() || !m_registry->hasPage(id)) {
        return false;
    }
    return isEntryDirty(m_registry->entry(id));
}

void ApplicationController::rebuildDirtyPageSet() const
{
    // Valid before the walk: the walk calls isDirty() of module code, which
    // can announce a change and invalidate the set again. That must stay.
    m_dirtyPageSetValid = true;
    m_dirtyPageSet.clear();
    // Each dirty page counts for itself and for every ancestor. The registry
    // refuses a page with more than MaxParentChainHops ancestors, so the walk
    // up reaches a root within that many steps. The walk stops at an ancestor
    // that is in the set already, since the ancestors above it are too.
    for (const PageRegistry::Entry& entry : m_registry->allPagesRef()) {
        if (!isEntryDirty(entry)) {
            continue;
        }
        QString cursor = entry.id;
        for (int i = 0; i <= PageRegistry::MaxParentChainHops && !cursor.isEmpty(); ++i) {
            if (m_dirtyPageSet.contains(cursor)) {
                break;
            }
            m_dirtyPageSet.insert(cursor);
            cursor = m_registry->parentIdOf(cursor);
        }
    }
}

void ApplicationController::notify(const QString& text)
{
    if (text.isEmpty()) {
        return;
    }
    Q_EMIT notificationRequested(text);
}

void ApplicationController::notifyFilesWritten()
{
    Q_EMIT filesWritten();
}

bool ApplicationController::addNotice(Notice* notice)
{
    if (!notice) {
        qWarning() << "ApplicationController::addNotice: null notice";
        return false;
    }
    if (notice->thread() != thread()) {
        qWarning() << "ApplicationController::addNotice: refused a notice from another thread";
        return false;
    }
    if (m_notices.contains(QPointer<Notice>(notice))) {
        qWarning() << "ApplicationController::addNotice: notice added already";
        return false;
    }
    if (!notice->parent()) {
        notice->setParent(this);
    }
    m_notices.append(notice);
    // Queued: destroyed() runs inside the dying object's destructor, and the
    // list is read by QML. Once the queued call runs, the QPointer reads null.
    connect(notice, &QObject::destroyed, this, &ApplicationController::pruneNotices, Qt::QueuedConnection);
    Q_EMIT noticesChanged();
    return true;
}

QList<Notice*> ApplicationController::notices() const
{
    QList<Notice*> live;
    live.reserve(m_notices.size());
    for (const QPointer<Notice>& notice : m_notices) {
        if (notice) {
            live.append(notice.data());
        }
    }
    return live;
}

void ApplicationController::pruneNotices()
{
    if (m_notices.removeIf([](const QPointer<Notice>& notice) {
            return notice.isNull();
        })
        > 0) {
        Q_EMIT noticesChanged();
    }
}

bool ApplicationController::removeNotice(Notice* notice)
{
    if (!notice) {
        return false;
    }
    const qsizetype removed = m_notices.removeAll(QPointer<Notice>(notice));
    if (removed > 0) {
        disconnect(notice, &QObject::destroyed, this, &ApplicationController::pruneNotices);
        Q_EMIT noticesChanged();
        return true;
    }
    return false;
}

bool ApplicationController::addUnsavedChangesMessage(Notice* message)
{
    if (!message) {
        qWarning() << "ApplicationController::addUnsavedChangesMessage: null message";
        return false;
    }
    if (message->thread() != thread()) {
        qWarning() << "ApplicationController::addUnsavedChangesMessage: refused a message from another thread";
        return false;
    }
    if (m_unsavedChangesMessages.contains(QPointer<Notice>(message))) {
        qWarning() << "ApplicationController::addUnsavedChangesMessage: message added already";
        return false;
    }
    if (!message->parent()) {
        message->setParent(this);
    }
    m_unsavedChangesMessages.append(message);
    connect(message, &Notice::textChanged, this, &ApplicationController::updateUnsavedChangesMessage);
    connect(message, &QObject::destroyed, this, &ApplicationController::pruneUnsavedChangesMessages,
            Qt::QueuedConnection);
    updateUnsavedChangesMessage();
    return true;
}

QString ApplicationController::unsavedChangesMessage() const
{
    return m_unsavedChangesMessage;
}

void ApplicationController::pruneUnsavedChangesMessages()
{
    m_unsavedChangesMessages.removeIf([](const QPointer<Notice>& message) {
        return message.isNull();
    });
    updateUnsavedChangesMessage();
}

void ApplicationController::updateUnsavedChangesMessage()
{
    QStringList texts;
    for (const QPointer<Notice>& message : std::as_const(m_unsavedChangesMessages)) {
        if (message && !message->text().isEmpty()) {
            texts.append(message->text());
        }
    }
    const QString joined = texts.join(QLatin1Char(' '));
    if (joined == m_unsavedChangesMessage) {
        return;
    }
    m_unsavedChangesMessage = joined;
    Q_EMIT unsavedChangesMessageChanged();
}

bool ApplicationController::setPageToggle(const QString& pageId, PageToggle* toggle)
{
    if (!m_registry->hasPage(pageId)) {
        qWarning() << "ApplicationController::setPageToggle: unknown page" << pageId;
        return false;
    }
    if (toggle && toggle->thread() != thread()) {
        qWarning() << "ApplicationController::setPageToggle: refused a toggle from another thread for" << pageId;
        return false;
    }
    const auto current = m_pageToggles.constFind(pageId);
    const bool had = current != m_pageToggles.cend();
    if (!toggle) {
        if (had) {
            m_pageToggles.remove(pageId);
            Q_EMIT pageTogglesChanged();
        }
        return true;
    }
    if (had && current->data() == toggle) {
        return true;
    }
    if (!toggle->parent()) {
        toggle->setParent(this);
    }
    // pageToggle() hands it to QML, which takes an object that an invokable
    // returns as its own, unless it is told otherwise, and can delete it.
    QJSEngine::setObjectOwnership(toggle, QJSEngine::CppOwnership);
    m_pageToggles.insert(pageId, toggle);
    connect(toggle, &QObject::destroyed, this, &ApplicationController::prunePageToggles,
            static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
    Q_EMIT pageTogglesChanged();
    return true;
}

PageToggle* ApplicationController::pageToggle(const QString& pageId) const
{
    return m_pageToggles.value(pageId).data();
}

void ApplicationController::prunePageToggles()
{
    if (m_pageToggles.removeIf([](const QHash<QString, QPointer<PageToggle>>::iterator it) {
            return it.value().isNull();
        })
        > 0) {
        Q_EMIT pageTogglesChanged();
    }
}

bool ApplicationController::setSidebarHeader(const QUrl& qmlSource, QObject* object)
{
    if (!qmlSource.isEmpty() && (!qmlSource.isValid() || qmlSource.isRelative())) {
        // The sidebar would resolve it against its own location and load
        // nothing.
        qWarning() << "ApplicationController::setSidebarHeader: refused a QML source that is not an absolute URL"
                   << qmlSource;
        return false;
    }
    if (object && object->thread() != thread()) {
        qWarning() << "ApplicationController::setSidebarHeader: refused an object from another thread";
        return false;
    }
    // The sidebar has nothing to build again for the same header.
    if (qmlSource == m_sidebarHeaderSource && object == m_sidebarHeaderObject.data()
        && (object != nullptr) == m_hasSidebarHeaderObject) {
        return true;
    }
    if (object && !object->parent()) {
        object->setParent(this);
    }
    if (m_sidebarHeaderObject) {
        disconnect(m_sidebarHeaderObject.data(), &QObject::destroyed, this, &ApplicationController::pruneSidebarHeader);
    }
    m_sidebarHeaderSource = qmlSource;
    m_sidebarHeaderObject = object;
    m_hasSidebarHeaderObject = object != nullptr;
    if (object) {
        connect(object, &QObject::destroyed, this, &ApplicationController::pruneSidebarHeader, Qt::QueuedConnection);
    }
    Q_EMIT sidebarHeaderChanged();
    return true;
}

QUrl ApplicationController::sidebarHeaderSource() const
{
    return m_sidebarHeaderSource;
}

QObject* ApplicationController::sidebarHeaderObject() const
{
    return m_sidebarHeaderObject.data();
}

void ApplicationController::pruneSidebarHeader()
{
    // The header's object is gone. The sidebar reads the object again and
    // rebuilds the header with null.
    if (m_hasSidebarHeaderObject && !m_sidebarHeaderObject) {
        m_hasSidebarHeaderObject = false;
        Q_EMIT sidebarHeaderChanged();
    }
}

bool ApplicationController::addHeaderControl(const QString& moduleId, const QUrl& qmlSource, QObject* object, int order,
                                             QObject* owner)
{
    if (qmlSource.isEmpty() || !qmlSource.isValid() || qmlSource.isRelative()) {
        qWarning() << "ApplicationController::addHeaderControl: refused a QML source that is not an absolute URL"
                   << qmlSource;
        return false;
    }
    if (object && object->thread() != thread()) {
        qWarning() << "ApplicationController::addHeaderControl: refused an object from another thread";
        return false;
    }
    if (owner && owner->thread() != thread()) {
        qWarning() << "ApplicationController::addHeaderControl: refused an owner from another thread";
        return false;
    }
    if (object) {
        if (!object->parent()) {
            object->setParent(this);
        }
        // headerControlsData() exposes the object to QML. Keep C++ ownership so
        // QML does not destroy it.
        QJSEngine::setObjectOwnership(object, QJSEngine::CppOwnership);
        connect(object, &QObject::destroyed, this, &ApplicationController::pruneHeaderControls,
                static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
    }
    if (owner) {
        connect(owner, &QObject::destroyed, this, &ApplicationController::pruneHeaderControls,
                static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
    }
    HeaderControlEntry entry;
    entry.moduleId = moduleId;
    entry.qmlSource = qmlSource;
    entry.object = object;
    entry.hasObject = object != nullptr;
    entry.order = order;
    entry.owner = owner;
    entry.hasOwner = owner != nullptr;
    entry.sequence = ++m_headerControlSequence;
    m_headerControls.append(std::move(entry));
    std::stable_sort(m_headerControls.begin(), m_headerControls.end(),
                     [](const HeaderControlEntry& a, const HeaderControlEntry& b) {
                         if (a.order != b.order) {
                             return a.order < b.order;
                         }
                         if (a.moduleId != b.moduleId) {
                             return a.moduleId < b.moduleId;
                         }
                         return a.sequence < b.sequence;
                     });
    Q_EMIT headerControlsChanged();
    return true;
}

void ApplicationController::removeHeaderControls(const QString& moduleId, const QObject* owner)
{
    const qsizetype removed = m_headerControls.removeIf([&moduleId, owner](const HeaderControlEntry& entry) {
        if (entry.moduleId != moduleId) {
            return false;
        }
        return owner == nullptr || (entry.hasOwner && entry.owner.data() == owner);
    });
    if (removed > 0) {
        Q_EMIT headerControlsChanged();
    }
}

void ApplicationController::removeHeaderControlsForOwner(const QObject* owner)
{
    if (!owner) {
        return;
    }
    const qsizetype removed = m_headerControls.removeIf([owner](const HeaderControlEntry& entry) {
        return entry.hasOwner && entry.owner.data() == owner;
    });
    if (removed > 0) {
        Q_EMIT headerControlsChanged();
    }
}

QList<ApplicationController::HeaderControl> ApplicationController::headerControls() const
{
    QList<HeaderControl> list;
    list.reserve(m_headerControls.size());
    for (const HeaderControlEntry& entry : m_headerControls) {
        if ((entry.hasObject && !entry.object) || (entry.hasOwner && !entry.owner)) {
            continue;
        }
        list.append(HeaderControl{entry.moduleId, entry.qmlSource, entry.object.data(), entry.order});
    }
    return list;
}

QVariantList ApplicationController::headerControlsData() const
{
    QVariantList list;
    list.reserve(m_headerControls.size());
    for (const HeaderControlEntry& entry : m_headerControls) {
        if ((entry.hasObject && !entry.object) || (entry.hasOwner && !entry.owner)) {
            continue;
        }
        QVariantMap map;
        map.insert(QStringLiteral("id"), QString::number(entry.sequence));
        map.insert(QStringLiteral("moduleId"), entry.moduleId);
        map.insert(QStringLiteral("qmlSource"), entry.qmlSource);
        map.insert(QStringLiteral("object"), QVariant::fromValue<QObject*>(entry.object.data()));
        map.insert(QStringLiteral("hasObject"), entry.hasObject);
        map.insert(QStringLiteral("order"), entry.order);
        list.append(std::move(map));
    }
    return list;
}

void ApplicationController::pruneHeaderControls()
{
    const qsizetype removed = m_headerControls.removeIf([](const HeaderControlEntry& entry) {
        return (entry.hasObject && entry.object.isNull()) || (entry.hasOwner && entry.owner.isNull());
    });
    if (removed > 0) {
        Q_EMIT headerControlsChanged();
    }
}

bool ApplicationController::registerConfigFile(const ConfigFileEntry& entry, QObject* owner)
{
    if (entry.ownerId.trimmed().isEmpty() || ModuleMetadataKeys::hasControlCharacter(entry.ownerId)) {
        qWarning() << "ApplicationController::registerConfigFile: refused an empty or invalid ownerId";
        return false;
    }
    if (!QDir::isAbsolutePath(entry.filePath) || entry.filePath.startsWith(QLatin1Char(':'))
        || ModuleMetadataKeys::hasControlCharacter(entry.filePath)) {
        qWarning() << "ApplicationController::registerConfigFile: refused an invalid filePath" << entry.filePath;
        return false;
    }
    const QString fileName = QFileInfo(entry.filePath).fileName();
    if (fileName.isEmpty() || fileName == QLatin1String(".") || fileName == QLatin1String("..")) {
        qWarning() << "ApplicationController::registerConfigFile: refused a filePath with no file name"
                   << entry.filePath;
        return false;
    }
    if (owner && owner->thread() != thread()) {
        qWarning() << "ApplicationController::registerConfigFile: refused an owner from another thread";
        return false;
    }

    ConfigFileEntry normalized = entry;
    if (normalized.ownerName.isEmpty()) {
        normalized.ownerName = normalized.ownerId;
    }
    normalized.hasError = normalized.hasError || !normalized.error.isEmpty();

    for (ConfigFileRecord& existing : m_configFiles) {
        if (existing.hasOwner && existing.owner.isNull()) {
            continue;
        }
        const bool sameOwner =
            (existing.hasOwner == (owner != nullptr)) && (!existing.hasOwner || existing.owner.data() == owner);
        if (sameOwner && existing.entry.ownerId == normalized.ownerId
            && existing.entry.filePath == normalized.filePath) {
            if (existing.entry == normalized) {
                return true;
            }
            existing.entry = std::move(normalized);
            Q_EMIT configFilesChanged();
            return true;
        }
    }

    if (owner) {
        connect(owner, &QObject::destroyed, this, &ApplicationController::pruneConfigFiles,
                static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
    }

    ConfigFileRecord record;
    record.entry = std::move(normalized);
    record.owner = owner;
    record.hasOwner = owner != nullptr;
    record.sequence = ++m_configFileSequence;
    m_configFiles.append(std::move(record));
    std::stable_sort(m_configFiles.begin(), m_configFiles.end(),
                     [](const ConfigFileRecord& a, const ConfigFileRecord& b) {
                         if (a.entry.ownerId != b.entry.ownerId) {
                             return a.entry.ownerId < b.entry.ownerId;
                         }
                         return a.sequence < b.sequence;
                     });
    Q_EMIT configFilesChanged();
    return true;
}

bool ApplicationController::updateConfigFileError(const QString& ownerId, const QString& filePath, const QString& error)
{
    bool found = false;
    bool changed = false;
    const bool hasError = !error.isEmpty();
    for (ConfigFileRecord& record : m_configFiles) {
        if (record.hasOwner && record.owner.isNull()) {
            continue;
        }
        if (record.entry.ownerId == ownerId && record.entry.filePath == filePath) {
            found = true;
            if (record.entry.error != error || record.entry.hasError != hasError) {
                record.entry.error = error;
                record.entry.hasError = hasError;
                changed = true;
            }
        }
    }
    if (changed) {
        Q_EMIT configFilesChanged();
    }
    return found;
}

void ApplicationController::removeConfigFiles(const QString& ownerId, const QObject* owner)
{
    const qsizetype removed = m_configFiles.removeIf([&ownerId, owner](const ConfigFileRecord& record) {
        if (record.entry.ownerId != ownerId) {
            return false;
        }
        return owner == nullptr || (record.hasOwner && record.owner.data() == owner);
    });
    if (removed > 0) {
        Q_EMIT configFilesChanged();
    }
}

void ApplicationController::removeConfigFilesForOwner(const QObject* owner)
{
    if (!owner) {
        return;
    }
    const qsizetype removed = m_configFiles.removeIf([owner](const ConfigFileRecord& record) {
        return record.hasOwner && record.owner.data() == owner;
    });
    if (removed > 0) {
        Q_EMIT configFilesChanged();
    }
}

QList<ConfigFileEntry> ApplicationController::configFiles() const
{
    QList<ConfigFileEntry> list;
    list.reserve(m_configFiles.size());
    for (const ConfigFileRecord& record : m_configFiles) {
        if (record.hasOwner && !record.owner) {
            continue;
        }
        list.append(record.entry);
    }
    return list;
}

QVariantList ApplicationController::configFilesData() const
{
    QVariantList list;
    list.reserve(m_configFiles.size());
    for (const ConfigFileRecord& record : m_configFiles) {
        if (record.hasOwner && !record.owner) {
            continue;
        }
        QVariantMap map;
        map.insert(QStringLiteral("ownerId"), record.entry.ownerId);
        map.insert(QStringLiteral("ownerName"), record.entry.ownerName);
        map.insert(QStringLiteral("filePath"), record.entry.filePath);
        map.insert(QStringLiteral("error"), record.entry.error);
        map.insert(QStringLiteral("hasError"), record.entry.hasError);
        map.insert(QStringLiteral("canOpen"), record.entry.canOpen);
        list.append(std::move(map));
    }
    return list;
}

void ApplicationController::pruneConfigFiles()
{
    const qsizetype removed = m_configFiles.removeIf([](const ConfigFileRecord& record) {
        return record.hasOwner && record.owner.isNull();
    });
    if (removed > 0) {
        Q_EMIT configFilesChanged();
    }
}

void ApplicationController::scheduleDirtyPagesChanged()
{
    // Every change that can make isPageDirty() answer otherwise comes through
    // here, so a read that follows it, before the signal, is correct too.
    m_dirtyPageSetValid = false;
    if (m_dirtyPagesChangedQueued) {
        return;
    }
    m_dirtyPagesChangedQueued = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            m_dirtyPagesChangedQueued = false;
            Q_EMIT dirtyPagesChanged();
        },
        Qt::QueuedConnection);
}

QStringList ApplicationController::parentChainFor(const QString& id) const
{
    // PageRegistry::registerPage refuses a parent that is not registered yet
    // and a page with more than PageRegistry::MaxParentChainHops ancestors,
    // so following at most that many parent links always reaches a root.
    QStringList chain;
    QString cursor = id;
    for (int i = 0; i < PageRegistry::MaxParentChainHops; ++i) {
        if (!m_registry->hasPage(cursor)) {
            // Unknown id is a legitimate query path (QML probing during
            // bootstrap before pages are registered). Return whatever
            // we've collected so far, without warning.
            return chain;
        }
        // parentIdOf, not entry(): the walk needs one field per hop, and
        // entry() returns a full Entry copy to be discarded immediately.
        const QString parent = m_registry->parentIdOf(cursor);
        if (parent.isEmpty()) {
            return chain;
        }
        chain.prepend(parent);
        cursor = parent;
    }
    // Followed every hop allowed: the page has exactly
    // PageRegistry::MaxParentChainHops ancestors, and the last one reached
    // is a root.
    return chain;
}

QString ApplicationController::titlePathFor(const QString& id) const
{
    QStringList crumbs;
    QStringList chain = parentChainFor(id);
    chain.append(id);
    for (const QString& pageId : std::as_const(chain)) {
        const QString title = m_registry->entry(pageId).title;
        if (!title.isEmpty()) {
            crumbs.append(title);
        }
    }
    return crumbs.join(titlePathSeparator());
}

QString ApplicationController::titlePathSeparator()
{
    // U+203A (›). A QStringLiteral, not QLatin1String: the separator is
    // multibyte UTF-8, which QLatin1String would read byte by byte.
    return QStringLiteral(" › ");
}

void ApplicationController::trackDomain(StagingDomain* domain)
{
    // Every caller (registerPage, registerDomain) refuses a cross-thread
    // domain before it gets here.
    const QPointer<StagingDomain> tracked(domain);
    if (m_domains.contains(tracked)) {
        // Same domain registered twice (e.g. once via registerPage and
        // once via registerDomain). Connecting `dirtyChanged` a second
        // time would double-fire `recomputeDirty()` per emit — silently
        // wastes work and is always a caller bug.
        qWarning() << "ApplicationController::trackDomain: domain already tracked, ignoring";
        return;
    }
    m_domains.append(tracked);
    // Qt::UniqueConnection guards against the (already-checked-above) duplicate
    // registration path picking up a stale entry whose QPointer outlived its
    // pointee — defense-in-depth so double-tracking can never double-fire.
    connect(domain, &StagingDomain::dirtyChanged, this, &ApplicationController::onDomainDirtyChanged,
            Qt::UniqueConnection);
    // A domain destroyed while dirty emits no dirtyChanged on its way out, so
    // without this the global flag would stay set until some other domain
    // toggled.
    connect(domain, &QObject::destroyed, this, &ApplicationController::onTrackedDomainDestroyed, Qt::UniqueConnection);
    // Run recomputeDirty unconditionally — even when the new domain
    // is clean, the walk compacts any null QPointer entries that
    // accumulated from previously-destroyed domains. The walk is O(N)
    // over a settings app's domains, which is negligible.
    recomputeDirty();
    scheduleDirtyPagesChanged();
}

void ApplicationController::untrackDomain(StagingDomain* domain)
{
    const QPointer<StagingDomain> tracked(domain);
    if (!m_domains.contains(tracked)) {
        return;
    }
    disconnect(domain, &StagingDomain::dirtyChanged, this, &ApplicationController::onDomainDirtyChanged);
    disconnect(domain, &QObject::destroyed, this, &ApplicationController::onTrackedDomainDestroyed);
    m_domains.removeAll(tracked);
    // An attachment holds only tracked domains (attachDomainToPage).
    for (auto it = m_pageAttachments.begin(); it != m_pageAttachments.end(); ++it) {
        it->removeAll(tracked);
    }
    pruneAttachments();
    recomputeDirty();
    scheduleDirtyPagesChanged();
}

void ApplicationController::pruneAttachments()
{
    for (auto it = m_pageAttachments.begin(); it != m_pageAttachments.end();) {
        it->removeIf([](const QPointer<StagingDomain>& domain) {
            return domain.isNull();
        });
        if (it->isEmpty()) {
            it = m_pageAttachments.erase(it);
        } else {
            ++it;
        }
    }
}

void ApplicationController::onTrackedDomainDestroyed()
{
    // A page that was dirty through the domain is not dirty any more, also
    // before the queued call below runs.
    m_dirtyPageSetValid = false;
    // Queued: destroyed() runs inside the dying object's destructor, and the
    // recompute calls isDirty() on every other domain. By the time the queued
    // call runs, the dead entry's QPointer reads null and is compacted away,
    // from m_domains and from the page attachments.
    QMetaObject::invokeMethod(
        this,
        [this]() {
            pruneAttachments();
            recomputeDirty();
            scheduleDirtyPagesChanged();
        },
        Qt::QueuedConnection);
}

void ApplicationController::onDomainDirtyChanged()
{
    // Queued and coalesced, so a batch costs one, even inside a transaction.
    scheduleDirtyPagesChanged();
    // During applyAll / discardAll batches the outer transaction
    // emits a single recomputeDirty at the end (A15 followup) —
    // skip the per-edge walk so the batch is O(N) overall.
    if (m_inTransaction) {
        return;
    }
    recomputeDirty();
}

void ApplicationController::recomputeDirty()
{
    if (foldDirty()) {
        m_dirtyNotifyPending = false;
        Q_EMIT dirtyChanged();
    }
}

bool ApplicationController::foldDirty()
{
    // Re-entrancy guard. `isDirty()` is a virtual exposed for
    // subclass override; a misbehaving override that emits
    // dirtyChanged from inside its getter would route through
    // onDomainDirtyChanged into recomputeDirty while the outer call
    // still holds iterators into m_domains — UB on QList erase.
    //
    // When the guard rejects a re-entrant call, record that a
    // cascaded recompute was requested so we can replay it on the
    // next event-loop turn. Without this, the outer walk would
    // observe pre-cascade `isDirty()` values and the cascaded dirty
    // edge would never be reflected in m_dirty (silently swallowed).
    if (m_recomputingDirty) {
        m_recomputeDirtyPending = true;
        return false;
    }
    m_recomputingDirty = true;
    auto guard = qScopeGuard([this]() {
        m_recomputingDirty = false;
        // Replay a deferred recompute on the next event-loop turn
        // if any was requested while we were running. Queued so the
        // call stack unwinds first — direct dispatch here would
        // re-arm the guard recursively.
        if (m_recomputeDirtyPending) {
            m_recomputeDirtyPending = false;
            QMetaObject::invokeMethod(this, &ApplicationController::recomputeDirty, Qt::QueuedConnection);
        }
    });

    // Single pass: compact null QPointers and compute the dirty fold
    // together. A domain that was destroyed while tracked leaves a null
    // entry in m_domains; the contract is "domains outlive the controller"
    // but a poorly-ordered teardown shouldn't leak entries across the
    // lifetime of a long-running app.
    bool any = false;
    auto writeIt = m_domains.begin();
    for (auto readIt = m_domains.begin(); readIt != m_domains.end(); ++readIt) {
        if (!*readIt) {
            continue;
        }
        if ((*readIt)->isDirty()) {
            any = true;
        }
        if (writeIt != readIt) {
            *writeIt = *readIt;
        }
        ++writeIt;
    }
    if (writeIt != m_domains.end()) {
        m_domains.erase(writeIt, m_domains.end());
    }
    if (any == m_dirty) {
        return false;
    }
    m_dirty = any;
    return true;
}

} // namespace PhosphorControl
