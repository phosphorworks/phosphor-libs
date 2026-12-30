// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/SidebarRows.h"

#include "PhosphorControl/PageRegistry.h"
#include "PhosphorControl/SearchRanker.h"

#include <QSet>

#include <algorithm>
#include <functional>
#include <ranges>

namespace PhosphorControl {

namespace {

// Every walk here descends PageRegistry's child index from a registered
// parent, and carries no depth bound or cycle guard of its own. registerPage
// refuses a parent that is not registered yet and a page with more than
// PageRegistry::MaxParentChainHops ancestors, and never removes or reparents
// an entry, so the tree is acyclic and no deeper than that: each descent
// terminates, with recursion no deeper than MaxParentChainHops + 1 frames.

// The one place a flat-mode override is applied as a plain title lookup — the
// flat rail walk and the Q_INVOKABLE Breadcrumbs calls both go through here,
// so the rail and the crumb cannot disagree about a leaf's flat title. The
// SEARCH walk is the deliberate exception: it needs the found/not-found
// distinction (an overridden id drops its breadcrumb), so it reads the map
// directly at its flatOverridden branch.
QString flatTitleOf(const QString& pageId, const QString& registeredTitle, const QVariantMap& flatTitleOverrides)
{
    const auto it = flatTitleOverrides.constFind(pageId);
    return it == flatTitleOverrides.constEnd() ? registeredTitle : it.value().toString();
}

// Role keys stored as static QStringLiteral values so QVariantMap::insert and
// value() avoid per-row QString allocations.
const QString& pageIdKey()
{
    static const QString k = QStringLiteral("pageId");
    return k;
}
const QString& titleKey()
{
    static const QString k = QStringLiteral("title");
    return k;
}
const QString& iconSourceKey()
{
    static const QString k = QStringLiteral("iconSource");
    return k;
}
const QString& hasQmlSourceKey()
{
    static const QString k = QStringLiteral("hasQmlSource");
    return k;
}
const QString& depthKey()
{
    static const QString k = QStringLiteral("_depth");
    return k;
}
const QString& isCollapsibleHeaderKey()
{
    static const QString k = QStringLiteral("_isCollapsibleHeader");
    return k;
}
const QString& isDrillParentKey()
{
    static const QString k = QStringLiteral("_isDrillParent");
    return k;
}
const QString& isExpandedKey()
{
    static const QString k = QStringLiteral("_isExpanded");
    return k;
}
const QString& isDividerKey()
{
    static const QString k = QStringLiteral("_isDivider");
    return k;
}

QVariantMap makeRow(const QString& pageId, const QString& title, const QString& iconSource, bool hasQmlSource,
                    int depth, bool isCollapsibleHeader, bool isDrillParent, bool isExpanded, bool isDivider)
{
    QVariantMap row;
    row.insert(pageIdKey(), pageId);
    row.insert(titleKey(), title);
    row.insert(iconSourceKey(), iconSource);
    row.insert(hasQmlSourceKey(), hasQmlSource);
    row.insert(depthKey(), depth);
    row.insert(isCollapsibleHeaderKey(), isCollapsibleHeader);
    row.insert(isDrillParentKey(), isDrillParent);
    row.insert(isExpandedKey(), isExpanded);
    row.insert(isDividerKey(), isDivider);
    return row;
}

QVariantMap makeDivider(const QString& pageId, int depth)
{
    return makeRow(pageId, QString(), QString(), false, depth, false, false, false, true);
}

bool rowIsDivider(const QVariantMap& row)
{
    return row.value(isDividerKey()).toBool();
}

// Shared by the flat and tree walks: the rows a trailing seam was meant to
// separate can filter out, leaving the divider as the last row and the rail
// drawing a separator under nothing.
void trimTrailingDividers(QVariantList& out)
{
    while (!out.isEmpty() && rowIsDivider(out.last().toMap())) {
        out.removeLast();
    }
}

// An absent id counts as EXPANDED: the rail starts open, so only an explicit
// false collapses. Mirrors Sidebar's _isExpanded.
bool isExpanded(const QVariantMap& expandedCategories, const QString& id)
{
    const auto it = expandedCategories.constFind(id);
    if (it == expandedCategories.constEnd()) {
        return true;
    }
    return it.value() != QVariant(false);
}

// The single shared "up to two navigable descendants" walk, taking the scope's
// already-fetched visible children so no caller pays for the
// subtree-descending visibility test twice. All three callers — the flat
// walk's kept-header decision, the tree walk's drill-row decision and
// resolveDrillScope — reach it directly, so there is one implementation and
// they cannot disagree about what "enterable" means. It stops at TWO because
// all three only need zero / exactly-one / more-than-one:
//   0  -> for a non-empty list, not reached today: PageRegistry's visibility
//         rule hides a virtual node unless a navigable descendant is visible,
//         so every entry visibleChildPages hands back has at least one. The
//         callers' handling stays because it is cheap and stays correct if
//         that rule ever loosens: the tree walk drops the row,
//         resolveDrillScope evicts the rail out of the scope, and the flat
//         walk falls through to the dissolve branch.
//   1  -> the drill step is pure friction: the tree walk flattens the row to
//         that descendant (under the PARENT's title and icon), the flat walk
//         dissolves the parent and the lone leaf emits under ITS OWN title
//         (flatTitleOverrides is how a caller retitles it), and it is NOT a
//         drill target.
//   2+ -> a real drill target; the flat walk keeps the parent as a
//         collapsible header row.
// (The lib has no QML test harness, so two copies of this walk would ship green
// the moment they diverged, which is exactly what happened when resolveDrillScope
// was first written with its own copy that counted to one.)
// Compact result of probing up to two navigable descendants without heap
// allocating a QList for the 0 / 1 / 2+ decision.
struct NavigableProbe
{
    int count = 0;
    PageRegistry::Entry first;
};

void gatherUpToTwoNavigable(const PageRegistry* registry, const QList<PageRegistry::Entry>& sub, NavigableProbe& probe)
{
    for (const PageRegistry::Entry& g : sub) {
        if (probe.count > 1) {
            return;
        }
        if (!g.qmlSource.isEmpty()) {
            if (probe.count == 0) {
                probe.first = g;
            }
            ++probe.count;
            if (probe.count > 1) {
                return;
            }
        }
        const QList<PageRegistry::Entry> grandKids = registry->visibleChildPages(g.id);
        if (!grandKids.isEmpty()) {
            gatherUpToTwoNavigable(registry, grandKids, probe);
        }
    }
}

NavigableProbe firstTwoNavigableUnder(const PageRegistry* registry, const QList<PageRegistry::Entry>& kids)
{
    NavigableProbe probe;
    gatherUpToTwoNavigable(registry, kids, probe);
    return probe;
}

bool isCategoryHeading(const PageRegistry::Entry& entry)
{
    return entry.qmlSource.isEmpty() && entry.id.startsWith(QLatin1String("@category/"));
}

int badgeCountFor(const QVariantMap& badgeCounts, const QString& id)
{
    const int value = badgeCounts.value(id).toInt();
    return value > 0 ? value : 0;
}

int ownDirtyFor(const ApplicationController* controller, const PageRegistry::Entry& entry)
{
    return (controller && !entry.qmlSource.isEmpty() && controller->isPageOwnDirty(entry.id)) ? 1 : 0;
}

QVariantMap makeNavHeading(const QString& text)
{
    QVariantMap item;
    item.insert(QStringLiteral("heading"), true);
    item.insert(QStringLiteral("text"), text);
    return item;
}

QVariantMap makeNavDivider()
{
    QVariantMap item;
    item.insert(QStringLiteral("divider"), true);
    return item;
}

QVariantMap makeNavLeaf(const QString& id, const QString& text, const QString& icon, int count)
{
    QVariantMap item;
    item.insert(QStringLiteral("id"), id);
    item.insert(QStringLiteral("text"), text);
    item.insert(QStringLiteral("icon"), icon);
    item.insert(QStringLiteral("count"), count);
    return item;
}

QVariantMap makeNavParent(const QString& id, const QString& text, const QString& icon, bool drill, int count,
                          QVariantList children)
{
    QVariantMap item;
    if (!id.isEmpty()) {
        item.insert(QStringLiteral("id"), id);
    }
    item.insert(QStringLiteral("text"), text);
    item.insert(QStringLiteral("icon"), icon);
    if (drill) {
        item.insert(QStringLiteral("drill"), true);
    }
    item.insert(QStringLiteral("count"), count);
    item.insert(QStringLiteral("children"), std::move(children));
    return item;
}

bool isPlainNavLeaf(const QVariantMap& item)
{
    return !item.value(QStringLiteral("heading")).toBool() && !item.value(QStringLiteral("divider")).toBool()
        && !item.contains(QStringLiteral("children"));
}

void trimNavDividers(QVariantList& items)
{
    QVariantList cleaned;
    cleaned.reserve(items.size());
    for (const QVariant& value : std::as_const(items)) {
        const QVariantMap map = value.toMap();
        const bool isDiv = map.value(QStringLiteral("divider")).toBool();
        const bool isHead = map.value(QStringLiteral("heading")).toBool();
        if (isDiv) {
            if (cleaned.isEmpty()) {
                continue;
            }
            const QVariantMap prev = cleaned.last().toMap();
            if (prev.value(QStringLiteral("divider")).toBool() || prev.value(QStringLiteral("heading")).toBool()) {
                continue;
            }
            cleaned.append(value);
            continue;
        }
        if (isHead) {
            while (!cleaned.isEmpty() && cleaned.last().toMap().value(QStringLiteral("divider")).toBool()) {
                cleaned.removeLast();
            }
        }
        cleaned.append(value);
    }
    while (!cleaned.isEmpty() && cleaned.last().toMap().value(QStringLiteral("divider")).toBool()) {
        cleaned.removeLast();
    }
    items = std::move(cleaned);
}

} // namespace

SidebarRows::SidebarRows(QObject* parent)
    : QObject(parent)
{
}

SidebarRows::~SidebarRows() = default;

QString SidebarRows::dividerPrefix()
{
    return QStringLiteral("__divider__");
}

PageRegistry* SidebarRows::registry() const
{
    return m_registry;
}

void SidebarRows::setRegistry(PageRegistry* registry)
{
    if (m_registry == registry) {
        return;
    }
    disconnect(m_registryDestroyed);
    m_registry = registry;
    if (registry != nullptr) {
        // Relay the registry's death as a property change. QObject::destroyed()
        // fires before QPointer clears, so clear m_registry first so slots
        // reading registry() during teardown never see a half-destroyed object.
        m_registryDestroyed = connect(registry, &QObject::destroyed, this, [this]() {
            m_registry.clear();
            Q_EMIT registryChanged();
        });
    }
    Q_EMIT registryChanged();
}

ApplicationController* SidebarRows::controller() const
{
    return m_controller;
}

void SidebarRows::setController(ApplicationController* controller)
{
    if (m_controller == controller) {
        return;
    }
    disconnect(m_controllerDestroyed);
    m_controller = controller;
    if (controller != nullptr) {
        m_controllerDestroyed = connect(controller, &QObject::destroyed, this, [this]() {
            m_controller.clear();
            Q_EMIT controllerChanged();
        });
    }
    Q_EMIT controllerChanged();
}

QVariantList SidebarRows::build(bool flattenTree, const QString& searchText, const QString& currentParentId,
                                const QVariantMap& expandedCategories, const QVariantMap& flatTitleOverrides) const
{
    QVariantList out;
    if (m_registry == nullptr) {
        return out;
    }

    const QString prefix = dividerPrefix();

    // Folded ONCE, above the mode selection, and every branch below tests THIS
    // rather than the raw text. Mode selection used to test the untrimmed
    // string while the search walk trimmed and folded, so a query of only
    // spaces (or only combining marks, via dead keys / IME) satisfied neither:
    // it skipped flat/tree because the raw text was non-empty, then folded to
    // nothing and returned an empty list. The whole navigation rail went blank
    // with nothing on screen explaining why. "No usable query" now means the
    // same thing to all three walks.
    const QString needle = SearchRanker::foldForSearch(searchText.trimmed());

    // ── FLAT ────────────────────────────────────────────────────────────
    // One list of every visible navigable page, walked from the ROOT (drill
    // scope is meaningless here), in sibling order. Collapsible CATEGORY
    // headers dissolve — their leaves hoist to the surrounding depth — but a
    // no-QML DRILL parent applies the tree walk's own 0/1/2+ distinction
    // (via the same firstTwoNavigableUnder): zero visible descendants emits
    // nothing, exactly one dissolves the parent so the lone leaf emits in its
    // place UNDER ITS OWN TITLE (deliberately unlike the tree walk, which
    // promotes the leaf under the parent's title and icon — a flat rail has
    // no drill context to disambiguate a generic parent name, and
    // flatTitleOverrides is the caller's tool for retitling the leaf), and
    // two or more keep the parent as a collapsible header row with its
    // subtree indented one step under it. Dissolving those too used to strand
    // sibling leaves as orphaned rows with no parent to bind them to their
    // section. A parent that carries a QML page of its own never becomes a
    // header — it emits its own navigable row and its children follow at the
    // same indent; no such node is registered today, so if one appears,
    // decide then whether it should indent its subtree instead. A
    // TOP-LEVEL entry's hasDividerAfter fires after the last row its SUBTREE
    // emitted, so the tree's section seams survive flattening; leaf-level flags
    // are ignored because they are tuned for the tree rail's within-category
    // rhythm and would put a seam after nearly every row. Consecutive and
    // trailing dividers collapse, since intervening rows may have filtered out.
    if (flattenTree && needle.isEmpty()) {
        // `depth` is the registry depth, read only to find the top-level
        // seam; `rowDepth` is the emitted indent, which only steps under a
        // kept drill-parent header (dissolved categories add registry depth
        // but no visual depth). Each child's visible-children list is
        // fetched ONCE and handed to both the header decision and the
        // recursion, matching the tree and search walks — visibleChildPages
        // runs the subtree-descending visibility test per child, so a second
        // fetch doubles the walk for nothing.
        const std::function<void(const QList<PageRegistry::Entry>&, int, int)> emitLeaves =
            [&](const QList<PageRegistry::Entry>& kids, int depth, int rowDepth) {
                for (const PageRegistry::Entry& child : kids) {
                    const int before = out.size();

                    const QList<PageRegistry::Entry> childKids = m_registry->visibleChildPages(child.id);
                    const bool asHeader = child.qmlSource.isEmpty() && !child.isCollapsible
                        && firstTwoNavigableUnder(m_registry, childKids).count > 1;
                    const bool expanded = asHeader && isExpanded(expandedCategories, child.id);
                    // Whether the subtree should render at all: children
                    // exist, and a kept header is expanded (a collapsed
                    // header hides its subtree).
                    const bool wantDescend = !childKids.isEmpty() && (!asHeader || expanded);
                    if (asHeader) {
                        out.append(makeRow(child.id, flatTitleOf(child.id, child.title, flatTitleOverrides),
                                           child.iconSource, false, rowDepth, true, false, expanded, false));
                        if (wantDescend) {
                            emitLeaves(childKids, depth + 1, rowDepth + 1);
                        }
                    } else {
                        if (!child.qmlSource.isEmpty()) {
                            out.append(makeRow(child.id, flatTitleOf(child.id, child.title, flatTitleOverrides),
                                               child.iconSource, true, rowDepth, false, false, false, false));
                        }
                        if (wantDescend) {
                            emitLeaves(childKids, depth + 1, rowDepth);
                        }
                    }

                    // `out.size() > before` implies out is non-empty, so the
                    // divider probe on out.last() only runs when it is safe —
                    // and only for the rare top-level seam candidate at all.
                    if (depth == 0 && child.hasDividerAfter && out.size() > before
                        && !rowIsDivider(out.last().toMap())) {
                        out.append(makeDivider(prefix + QStringLiteral("flat/") + child.id, 0));
                    }
                }
            };
        emitLeaves(m_registry->visibleChildPages(QString()), 0, 0);

        trimTrailingDividers(out);
        return out;
    }

    // ── TREE ────────────────────────────────────────────────────────────
    if (needle.isEmpty()) {
        const std::function<void(const QString&, int, const QList<PageRegistry::Entry>&)> walk =
            [&](const QString& parentId, int depth, const QList<PageRegistry::Entry>& kids) {
                for (const PageRegistry::Entry& child : kids) {
                    // One lookup per child, reused for the has-children
                    // predicate AND the recursion.
                    const QList<PageRegistry::Entry> childKids = m_registry->visibleChildPages(child.id);
                    const bool childHasChildren = !childKids.isEmpty();
                    const bool collapsible = child.isCollapsible && childHasChildren;

                    QString rowPageId = child.id;
                    bool rowHasQml = !child.qmlSource.isEmpty();
                    bool isDrill = !collapsible && childHasChildren;

                    if (isDrill && !rowHasQml) {
                        // Collect up to two navigable descendants: zero means
                        // the drill leads nowhere (a row whose only content
                        // would be a Back button), exactly one means the drill
                        // step is pure friction and the row should navigate
                        // straight there, keeping the category's title/icon.
                        // Pass childKids straight in: it is exactly the visible
                        // child list the walk needs, already fetched above, so
                        // this does not repeat the subtree-descending visibility
                        // walk to re-derive it.
                        const NavigableProbe found = firstTwoNavigableUnder(m_registry, childKids);

                        if (found.count == 0) {
                            continue;
                        }
                        if (found.count == 1) {
                            rowPageId = found.first.id;
                            rowHasQml = true;
                            isDrill = false;
                        }
                    }

                    const bool expanded = collapsible && isExpanded(expandedCategories, child.id);
                    out.append(makeRow(rowPageId, child.title, child.iconSource, rowHasQml, depth, collapsible, isDrill,
                                       expanded, false));

                    if (expanded) {
                        walk(child.id, depth + 1, childKids);
                    }

                    // Section seam. The pageId carries parentId + child.id so
                    // it stays unique even with identical labels under
                    // different parents.
                    if (child.hasDividerAfter) {
                        out.append(makeDivider(prefix + parentId + QStringLiteral("/") + child.id, depth));
                    }
                }
            };
        walk(currentParentId, 0, m_registry->visibleChildPages(currentParentId));

        // Under `animations` the simple-mode page carries the seam and every
        // sibling after it is advanced-only, so in simple mode the divider is
        // the last row emitted and the rail would draw a separator under
        // nothing.
        trimTrailingDividers(out);
        return out;
    }

    // ── SEARCH ──────────────────────────────────────────────────────────
    // A flat match list from every scope. Dividers are suppressed: they carry
    // no match metadata and would break the result list's reading order.
    // Destinations already offered. A child's breadcrumb carries its ancestors'
    // titles, so a needle matching a CATEGORY title also matches every
    // descendant breadcrumb: the leaves emit their own rows, and then the
    // category wants to emit a landing row aimed at findFirstNavigable() —
    // which is one of those very leaves. Two rows, one destination, different
    // titles. The leaf's own row wins because it names the destination exactly
    // ("Snapping / Behavior"), where the category's names only the ancestor
    // ("Snapping") and relies on the reader knowing where it lands.
    QSet<QString> emitted;

    // Walk down until a navigable descendant appears, so a category-only
    // parent whose TITLE matches still routes the user somewhere useful.
    // Descendants already in `emitted` are skipped rather than returned: their
    // own row already offers that destination, and returning one would make the
    // caller's duplicate guard drop the category's landing row entirely even
    // though a second, un-emitted navigable descendant could have served it.
    // An emitted navigable child is still RECURSED INTO — the candidate may be
    // below it.
    const std::function<PageRegistry::Entry(const QString&)> findFirstNavigable =
        [&](const QString& parentId) -> PageRegistry::Entry {
        const QList<PageRegistry::Entry> kids = m_registry->visibleChildPages(parentId);
        for (const PageRegistry::Entry& child : kids) {
            if (!child.qmlSource.isEmpty() && !emitted.contains(child.id)) {
                return child;
            }
            const PageRegistry::Entry desc = findFirstNavigable(child.id);
            if (!desc.id.isEmpty()) {
                return desc;
            }
        }
        return {};
    };

    // Takes `kids` by parameter rather than re-fetching, mirroring the tree
    // walk above. visibleChildPages copies an Entry per child and runs the
    // visibility test (which descends the subtree) on each, and the caller has
    // already fetched this exact list to compute the has-children predicate —
    // search runs on every keystroke, so fetching it twice per node doubled the
    // walk for no new information.
    const std::function<void(const QList<PageRegistry::Entry>&, const QString&)> collect =
        [&](const QList<PageRegistry::Entry>& kids, const QString& breadcrumb) {
            for (const PageRegistry::Entry& child : kids) {
                const QList<PageRegistry::Entry> grandKids = m_registry->visibleChildPages(child.id);
                const bool grand = !grandKids.isEmpty();

                // A flat-mode OVERRIDDEN id must read the same as its rail row:
                // take the override and DROP the ancestor breadcrumb, since the
                // override exists precisely because the registered title reads
                // wrong without its ancestors — which is what a breadcrumb would
                // restore. Non-overridden rows keep their breadcrumb even though
                // the flat rail shows none: search results span every scope, so
                // ancestor context is the only thing telling same-named leaves
                // apart.
                const auto override_ = flatTitleOverrides.constFind(child.id);
                const bool flatOverridden = flattenTree && override_ != flatTitleOverrides.constEnd();
                const QString childBreadcrumb = flatOverridden
                    ? override_.value().toString()
                    : (breadcrumb.isEmpty() ? child.title : breadcrumb + QStringLiteral(" / ") + child.title);

                // Always recurse so descendants can match. grandKids is handed
                // down rather than re-fetched inside.
                if (grand) {
                    collect(grandKids, childBreadcrumb);
                }

                // Folded on both sides via the SAME helper the global index uses, so
                // the rail and global search agree on what "matches".
                const bool matchesNeedle = SearchRanker::foldForSearch(childBreadcrumb).contains(needle);
                if (!child.qmlSource.isEmpty()) {
                    if (matchesNeedle) {
                        out.append(
                            makeRow(child.id, childBreadcrumb, child.iconSource, true, 0, false, false, false, false));
                        emitted.insert(child.id);
                    }
                } else if (matchesNeedle && grand) {
                    // findFirstNavigable skips ids already in `emitted`, so this
                    // is an un-offered destination or nothing at all. In tree
                    // mode a leaf's breadcrumb is `ancestor / leaf`, so any
                    // needle matching this category also matches every
                    // descendant, each of which emitted its own (more precise)
                    // row during the recursion above — the walk then usually
                    // finds nothing and no landing row is added. A flat override
                    // REPLACES the breadcrumb, so there a descendant can fail to
                    // match while the category matches, and this row is the only
                    // thing that would offer the destination.
                    const PageRegistry::Entry landing = findFirstNavigable(child.id);
                    if (!landing.id.isEmpty()) {
                        out.append(makeRow(landing.id, childBreadcrumb, landing.iconSource, true, 0, false, false,
                                           false, false));
                        emitted.insert(landing.id);
                    }
                }
            }
        };
    // Walk from the ROOT, not from currentParentId: search spans every scope
    // regardless of how deep the user has drilled. Rooting it at the drill
    // parent silently narrows the results to the current category while the
    // rail still looks top-level — the Back button that would explain the
    // scope is hidden whenever a search is active (Sidebar.qml) — so a user
    // inside "Snapping" searching for a Rules page would get an empty list and
    // no reason why. It would also make the ancestor breadcrumb above
    // pointless: every result would share the same prefix.
    collect(m_registry->visibleChildPages(QString()), QString());
    return out;
}

QString SidebarRows::resolveDrillScope(const QString& currentParentId) const
{
    if (currentParentId.isEmpty() || !m_registry) {
        return QString();
    }
    if (!m_registry->pageAllowedInCurrentMode(currentParentId)) {
        return QString();
    }

    // Mirror build()'s decision for this node EXACTLY, in build()'s own order.
    // build() computes:
    //     collapsible = isCollapsible && childHasChildren
    //     isDrill     = !collapsible && childHasChildren
    // and only then, under `isDrill && !rowHasQml`, runs the descendant count.
    // Every one of those clauses matters here:
    //   - childHasChildren FIRST, because a node with no visible children is a
    //     plain leaf row, never a scope,
    //   - collapsible BEFORE qmlSource, because build() gives it precedence: a
    //     collapsible category renders as an accordion header and is never a
    //     drill target, whatever qmlSource it carries,
    //   - qmlSource next, because a category with a page of its own is offered
    //     as a drill target without consulting its descendant count,
    //   - the count last, where 0 or 1 both mean "not an enterable scope".
    //
    // The child list is fetched ONCE and handed to the descendant walk below:
    // visibleChildPages runs the visibility test (which descends the subtree)
    // per child, and the walk's first act would otherwise be to fetch this
    // exact list again.
    const QList<PageRegistry::Entry> kids = m_registry->visibleChildPages(currentParentId);
    if (kids.isEmpty()) {
        return QString();
    }
    const PageRegistry::Entry scope = m_registry->entry(currentParentId);
    if (scope.isCollapsible) {
        return QString();
    }
    if (!scope.qmlSource.isEmpty()) {
        return currentParentId;
    }
    return firstTwoNavigableUnder(m_registry, kids).count > 1 ? currentParentId : QString();
}

QVariantMap SidebarRows::flatPageData(const QString& pageId, const QVariantMap& flatTitleOverrides) const
{
    if (m_registry == nullptr) {
        return {};
    }
    QVariantMap data = m_registry->pageData(pageId);
    if (data.isEmpty()) {
        // Unknown id — hand back the empty map rather than a dict carrying only
        // an overridden title, so the caller's "no such page" check still works.
        return data;
    }
    // PageRegistry's own key, not this file's row-role constant: this dict is
    // registry page-data, a different schema from the sidebar row.
    const QLatin1String titleKey = PageRegistry::titleKey();
    data.insert(titleKey, flatTitleOf(pageId, data.value(titleKey).toString(), flatTitleOverrides));
    return data;
}

QVariantList SidebarRows::navModel(bool flattenTree, const QVariantMap& flatTitleOverrides,
                                   const QVariantMap& badgeCounts) const
{
    const PageRegistry* const reg =
        m_registry ? m_registry.data() : (m_controller ? m_controller->registry() : nullptr);
    if (!reg) {
        return {};
    }
    const ApplicationController* const ctrl = m_controller.data();

    if (flattenTree) {
        const std::function<void(const QList<PageRegistry::Entry>&, QVariantList&, int&)> collectFlatLeaves =
            [&](const QList<PageRegistry::Entry>& kids, QVariantList& leaves, int& countOut) {
                for (const PageRegistry::Entry& child : kids) {
                    const QList<PageRegistry::Entry> childKids = reg->visibleChildPages(child.id);
                    if (!child.qmlSource.isEmpty()) {
                        const int count = ownDirtyFor(ctrl, child) + badgeCountFor(badgeCounts, child.id);
                        countOut += count;
                        leaves.append(makeNavLeaf(child.id, flatTitleOf(child.id, child.title, flatTitleOverrides),
                                                  child.iconSource, count));
                    } else {
                        countOut += badgeCountFor(badgeCounts, child.id);
                    }
                    if (!childKids.isEmpty()) {
                        collectFlatLeaves(childKids, leaves, countOut);
                    }
                }
            };

        const std::function<QVariantList(const QList<PageRegistry::Entry>&, int, int&)> buildFlat =
            [&](const QList<PageRegistry::Entry>& kids, int depth, int& subtotalOut) {
                QVariantList out;
                for (const PageRegistry::Entry& child : kids) {
                    const qsizetype before = out.size();
                    const QList<PageRegistry::Entry> childKids = reg->visibleChildPages(child.id);

                    if (isCategoryHeading(child)) {
                        if (childKids.isEmpty()) {
                            continue;
                        }
                        int subCount = 0;
                        QVariantList subItems = buildFlat(childKids, depth + 1, subCount);
                        if (subItems.isEmpty()) {
                            continue;
                        }
                        out.append(makeNavHeading(child.title));
                        for (QVariant& item : subItems) {
                            out.append(std::move(item));
                        }
                        subtotalOut += subCount + badgeCountFor(badgeCounts, child.id);
                        continue;
                    }

                    const bool asCategory = child.qmlSource.isEmpty() && !child.isCollapsible
                        && firstTwoNavigableUnder(reg, childKids).count > 1;
                    if (asCategory) {
                        QVariantList leaves;
                        int leafCount = 0;
                        collectFlatLeaves(childKids, leaves, leafCount);
                        if (!leaves.isEmpty()) {
                            const int total = leafCount + badgeCountFor(badgeCounts, child.id);
                            subtotalOut += total;
                            out.append(makeNavParent(child.id, flatTitleOf(child.id, child.title, flatTitleOverrides),
                                                     child.iconSource, false, total, std::move(leaves)));
                        }
                    } else {
                        if (!child.qmlSource.isEmpty()) {
                            const int count = ownDirtyFor(ctrl, child) + badgeCountFor(badgeCounts, child.id);
                            subtotalOut += count;
                            out.append(makeNavLeaf(child.id, flatTitleOf(child.id, child.title, flatTitleOverrides),
                                                   child.iconSource, count));
                        } else {
                            subtotalOut += badgeCountFor(badgeCounts, child.id);
                        }
                        if (!childKids.isEmpty()) {
                            int subCount = 0;
                            QVariantList subItems = buildFlat(childKids, depth + 1, subCount);
                            for (QVariant& item : subItems) {
                                out.append(std::move(item));
                            }
                            subtotalOut += subCount;
                        }
                    }

                    if (depth == 0 && child.hasDividerAfter && out.size() > before) {
                        out.append(makeNavDivider());
                    }
                }
                trimNavDividers(out);
                return out;
            };

        int rootCount = 0;
        return buildFlat(reg->visibleChildPages(QString()), 0, rootCount);
    }

    const std::function<QVariantList(const QList<PageRegistry::Entry>&, int&)> buildTree =
        [&](const QList<PageRegistry::Entry>& kids, int& subtotalOut) {
            QVariantList out;
            for (const PageRegistry::Entry& child : kids) {
                const QList<PageRegistry::Entry> childKids = reg->visibleChildPages(child.id);
                const bool hasKids = !childKids.isEmpty();

                if (isCategoryHeading(child)) {
                    if (!hasKids) {
                        continue;
                    }
                    int subCount = 0;
                    QVariantList subItems = buildTree(childKids, subCount);
                    if (subItems.isEmpty()) {
                        continue;
                    }
                    out.append(makeNavHeading(child.title));
                    for (QVariant& item : subItems) {
                        out.append(std::move(item));
                    }
                    subtotalOut += subCount + badgeCountFor(badgeCounts, child.id);
                    if (child.hasDividerAfter) {
                        out.append(makeNavDivider());
                    }
                    continue;
                }

                if (!hasKids) {
                    if (child.qmlSource.isEmpty()) {
                        continue;
                    }
                    const int count = ownDirtyFor(ctrl, child) + badgeCountFor(badgeCounts, child.id);
                    subtotalOut += count;
                    out.append(makeNavLeaf(child.id, child.title, child.iconSource, count));
                    if (child.hasDividerAfter) {
                        out.append(makeNavDivider());
                    }
                    continue;
                }

                if (!child.isCollapsible && child.qmlSource.isEmpty()) {
                    const NavigableProbe found = firstTwoNavigableUnder(reg, childKids);
                    if (found.count == 0) {
                        continue;
                    }
                    if (found.count == 1) {
                        const int count = ownDirtyFor(ctrl, found.first) + badgeCountFor(badgeCounts, found.first.id)
                            + badgeCountFor(badgeCounts, child.id);
                        subtotalOut += count;
                        out.append(makeNavLeaf(found.first.id, child.title, child.iconSource, count));
                        if (child.hasDividerAfter) {
                            out.append(makeNavDivider());
                        }
                        continue;
                    }
                }

                int subCount = 0;
                QVariantList subItems = buildTree(childKids, subCount);
                if (subItems.isEmpty() && child.qmlSource.isEmpty()) {
                    continue;
                }
                const int total = ownDirtyFor(ctrl, child) + badgeCountFor(badgeCounts, child.id) + subCount;
                subtotalOut += total;
                const bool allPlainLeaves = std::ranges::all_of(subItems, [](const QVariant& item) {
                    return isPlainNavLeaf(item.toMap());
                });
                const bool asAccordion = child.isCollapsible && child.qmlSource.isEmpty() && allPlainLeaves;
                const bool drill = !asAccordion;
                const QString parentId = (drill && child.qmlSource.isEmpty()) ? QString() : child.id;
                out.append(makeNavParent(parentId, child.title, child.iconSource, drill, total, std::move(subItems)));
                if (child.hasDividerAfter) {
                    out.append(makeNavDivider());
                }
            }
            trimNavDividers(out);
            return out;
        };

    int rootCount = 0;
    return buildTree(reg->visibleChildPages(QString()), rootCount);
}

} // namespace PhosphorControl
