// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
.pragma library

// Shared parent-chain walks for the search-reveal registry, used by every
// component that registers a searchAnchor and by SettingsFlickable itself,
// which owns the registry.

// The page's reveal registry: the first ancestor exposing registerSearchAnchor
// (a SettingsFlickable). Returns null if none is found, or if the page is
// closing: its functions do not work any more.
function pageFor(item) {
    var p = item ? item.parent : null;
    while (p) {
        if (p.searchAnchorsClosed === true)
            return null;

        if (typeof p.registerSearchAnchor === "function")
            return p;

        p = p.parent;
    }
    return null;
}

// Takes the anchor of an item that goes out of the page that has it. A page that
// closes too gets no call: its functions do not work any more.
function unregisterAnchor(registry, anchorId, item) {
    if (!registry || registry.searchAnchorsClosed === true)
        return;
    if (typeof registry.unregisterSearchAnchor === "function")
        registry.unregisterSearchAnchor(anchorId, item);
}

// Every SettingsCard ancestor, nearest first. A reveal must expand ALL of them:
// expanding only the nearest leaves the row invisible when an outer card is
// also collapsed, and the reveal then falls back to the top of the page for a
// reason nothing on screen explains.
function cardChainFor(item) {
    var chain = [];
    var p = item ? item.parent : null;
    while (p) {
        if (p.isSettingsCard === true)
            chain.push(p);

        p = p.parent;
    }
    return chain;
}

// Activates every ancestor tab container that exposes activateTabForItem(item)
// (such as TabExtensionSlot) so a search reveal inside an inactive tab switches
// to that tab before expanding cards and scrolling.
function activateTabsFor(item) {
    var p = item ? item.parent : null;
    while (p) {
        if (typeof p.activateTabForItem === "function")
            p.activateTabForItem(item);

        p = p.parent;
    }
}
