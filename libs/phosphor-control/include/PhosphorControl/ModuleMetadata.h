// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "PhosphorControl/PageRegistry.h"
#include "phosphorcontrol_export.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QLocale>
#include <QString>
#include <QStringList>

#include <optional>

namespace PhosphorControl {

/// A top-level sidebar category a module defines.
struct PHOSPHORCONTROL_EXPORT ModuleCategoryMetadata
{
    QString id;
    QString name;
    QString icon;
    int order = 0;
};

/// One page of a module, as its metadata describes it.
struct PHOSPHORCONTROL_EXPORT ModulePageMetadata
{
    /// Local to the module: `pointer` or `pointer/behavior`.
    QString id;
    QString name;
    QString icon;
    /// Empty for a page directly under the module (or under `category`), a
    /// local page id for a page under one of the module's own pages, or
    /// `<module>:<page>` for a page under another module's page.
    QString parent;
    /// A category to put the page in directly, instead of under its module.
    /// Exclusive with `parent`.
    QString category;
    /// The place of the page among the entries of its category: the lower
    /// value comes first. The `Order` of a module whose node is in the same
    /// category counts on the same scale. At one value, module nodes come
    /// before pages. Pages at one value follow the order of their modules
    /// (`Order`, name, id), then their declaration order. Absent, the page
    /// comes after every entry that has a place, and 0 is a place. Only a
    /// page with a `category` has one: parse() warns about any other `Order`
    /// and leaves it out.
    std::optional<int> order;
    /// Search terms for the page. ModuleHost passes them, with the module's
    /// own keywords, to its SearchController (ModuleHost::setSearchController),
    /// so the page is found before its module loads.
    QStringList keywords;
    /// The page's simple/advanced tier.
    PageRegistry::PageVisibility visibility = PageRegistry::PageVisibility::Always;
    /// Draw a divider after the page's sidebar row.
    bool dividerAfter = false;
    /// `"Group": true`: a sidebar node that only holds the module's pages
    /// under it. A group has no QML and no controller of the module, so
    /// ModuleContext::registerPage refuses one. The host gives it a
    /// placeholder controller that is never dirty, as it does for a module
    /// node. A group must have at least one local child page. It cannot have
    /// `Anchors`, a `Counterpart`, an extension point or a search entry, and
    /// no extension can target it.
    bool group = false;
    /// `"Collapsible": true`: the sidebar shows the page as an inline header
    /// whose children expand under it (PageRegistry::Entry::isCollapsible),
    /// before and after its module loads.
    bool collapsible = false;
    /// The page's other-mode counterpart: a local page id or
    /// `<module>:<page>`. Empty for none. See PageRegistry::Entry.
    QString counterpart;
    /// The page's section anchors: the names its QML reveals for a deep link
    /// (`<page>#<anchor>`, ApplicationController::setPendingAnchor). A search
    /// entry lands on one, and every anchor is also a place other modules can
    /// add a section, `before:<anchor>` and `after:<anchor>`, which the page's
    /// QML places with a ExtensionSlot next to the anchored section.
    QStringList anchors;
};

/// A named place on one of the module's pages that other modules may add a
/// section to, beyond the implicit `top`, `bottom`, `before:<anchor>` and
/// `after:<anchor>` slots every page has. The reserved id `anchors` declares
/// the version of a page's implicit slots instead.
struct PHOSPHORCONTROL_EXPORT ModuleExtensionPointMetadata
{
    /// The module's local page id.
    QString page;
    QString id;
    /// Bumped whenever the slot moves or its meaning changes, so extensions
    /// built for the old one are skipped rather than shown in the wrong place.
    int version = 1;
};

/// A section this module adds to another module's page.
struct PHOSPHORCONTROL_EXPORT ModuleExtensionMetadata
{
    /// Local to the module. the host knows it as `<module>:<id>`, the same form
    /// as a scoped page id, so an extension and a page of one module may share
    /// an id. The two never meet: extension ids name sections only
    /// (ModuleHost::refusedExtensions, extensionsOn), never sidebar pages.
    QString id;
    /// The target page, `<module>:<page>`.
    QString target;
    /// `top`, `bottom`, `before:<anchor>`, `after:<anchor>`, or the id of one
    /// of the target page's extension points. parse() only requires one;
    /// ModuleHost refuses the extension, with the reason, when the target page
    /// does not offer it.
    QString slot;
    /// The version of the slot the extension was built for.
    int targetVersion = 1;
    QString name;
    /// Search terms for the section, which ModuleHost indexes while the
    /// extension is active.
    QStringList keywords;
    int order = 0;
    /// The anchors of the rows in the section, which a search entry of the
    /// module can land on (ModuleSearchEntryMetadata::extension). They match
    /// the pattern of a page anchor. On the target page, the host scopes each
    /// one as `<module>:<anchor>`, the form of the section's own anchor, so
    /// it never meets an anchor of the page. Thus an anchor must not be the
    /// id of an extension of the module, and no two extensions of the module
    /// list one anchor.
    QStringList anchors;
    /// Optional icon name for the extension (for example on a tab button in
    /// TabExtensionSlot).
    QString icon = {};
};

/// A static search target on one of the module's pages: a setting or section
/// at one of the page's anchors. the host indexes these from the metadata, so
/// search finds them before the module loads.
struct PHOSPHORCONTROL_EXPORT ModuleSearchEntryMetadata
{
    /// The module's local page id. Empty when the entry is on a section that
    /// the module adds to another module's page (`extension`).
    QString page;
    /// The local id of one of the module's extensions, in place of `page`:
    /// the entry is a row of that section, on the extension's target page,
    /// while the extension is active. Exactly one of `page` and `extension`
    /// is set.
    QString extension;
    /// One of the anchors of the page, or of the extension.
    QString anchor;
    /// `"Kind": "Section"`. `"Setting"`, the default, leaves it false. A
    /// kind this PhosphorControl does not know is a warning, and parse() leaves that
    /// entry out, so an entry written for a newer PhosphorControl costs only itself.
    bool section = false;
    QString title;
    QStringList keywords;
    /// The row shows only in advanced mode (SearchEntry::advancedOnly). An
    /// error on a page that, or any of whose local ancestors, shows only in
    /// simple mode, where search could never offer it.
    bool advancedOnly = false;
};

/// The metadata a control module embeds with Q_PLUGIN_METADATA:
///
///     {
///       "Id": "display", "ApiVersion": 1,
///       "Name": "Display", "Name[de]": "Anzeige",
///       "Description": "...", "Icon": "video-display",
///       "Category": "hardware", "Parent": "devices", "Order": 20,
///       "Keywords": ["screen"], "TranslationDomain": "control-module-display",
///       "Version": "1.2.0", "AppDirectory": "display",
///       "ReleaseNotes": "phosphor-works/display/whatsnew.json",
///       "IssuesUrl": "https://example.org/org/display/issues",
///       "AppName": "Example Display",
///       "License": "GPL-3.0-or-later",
///       "SourceUrl": "https://example.org/org/display",
///       "DocumentationUrl": "https://example.org/docs/display",
///       "Categories": [{"Id": "...", "Name": "...", "Icon": "...", "Order": 0}],
///       "Pages": [{"Id": "colors", "Name": "Colors", "Icon": "...",
///                  "Parent": "", "Category": "input", "Order": 20, "Keywords": ["gamma"],
///                  "Visibility": "AdvancedOnly", "DividerAfter": false,
///                  "Counterpart": "", "Anchors": ["gamma"]},
///                 {"Id": "tools", "Name": "Tools", "Group": true, "Collapsible": true},
///                 {"Id": "tools/calibrate", "Name": "Calibrate", "Parent": "tools"}],
///       "ExtensionPoints": [{"Page": "colors", "Id": "profile", "Version": 1}],
///       "Extensions": [{"Id": "night-light", "Target": "input:pointer/behavior",
///                       "Slot": "after:acceleration", "TargetVersion": 1,
///                       "Name": "Night light", "Icon": "redshift-status-on",
///                       "Keywords": ["warm"], "Order": 10,
///                       "Anchors": ["temperature"]}],
///       "Search": [{"Page": "colors", "Anchor": "gamma", "Kind": "Setting", "Title": "Gamma",
///                   "Keywords": ["brightness"], "AdvancedOnly": false},
///                  {"Extension": "night-light", "Anchor": "temperature", "Title": "Color temperature"}],
///       "SearchProviders": false,
///       "Prepare": false,
///       "PrepareOrder": 0,
///       "PageAliases": {"old-page": "display:colors", "old-page#gamma": "display:colors#gamma"}
///     }
///
/// The localizable keys may carry `[<locale>]` variants (`Name[de]`,
/// `Name[pt_BR]`): `Name`, `Description` and `Keywords` on the module, `Name`
/// on a category, `Name` and `Keywords` on a page and on an extension, and
/// `Title` and `Keywords` on a search entry. A locale is written with '_',
/// never '-': `Name[pt-BR]` is never picked, and parse() warns about it.
/// phosphor_add_control_module_metadata() writes the variants into the module's
/// metadata from its translations when it is built, keyed by the language and
/// its script (`Name[de_Latn]`, `Name[zh_Hant]`) where only one catalog
/// claims them, so every locale of that language and script finds it, and by
/// the catalog's own language otherwise, in Qt's code for it (`nb`, never
/// `no`, and `zh_TW` for `zho_TW`). The bare code of a language Qt has
/// locales for in more than one script (`zh`, `sr`, `uz`) is never a key,
/// since every locale of the language lists it whatever its script: a catalog
/// for it is keyed by the script Qt reads it in (`Name[zh_Hans]`,
/// `Name[sr_Cyrl]`) even beside a regional catalog, which keeps its own key
/// (`Name[zh_CN]`), and the build fails when another catalog claims that key
/// too (`zh_Hans` beside `zh`). A language of one script keeps its bare key
/// (`Name[de]` beside `Name[de_AT]`). An old code for a language written in
/// more than one script that names no script is kept under its own key, which
/// no locale picks: the build warns about `sh` and asks for the script
/// (`sr_Latn`). The build keeps a usable variant written by hand, which wins
/// over the catalog's at the catalog's key, at the language and script when
/// the catalog keeps its own longer key, and at the bare language when the
/// catalog's script is the language's usual one, so a hand-written `Name[zh]`
/// counts as Simplified Chinese and holds off a `zh_CN` catalog but not a
/// `zh_TW` one. A variant written by hand uses Qt's code for the language
/// too, since `Name[no]` is never picked. parse() picks the best variant for
/// the locale, following the locale's UI languages from the most specific
/// form to the bare language (`de_Latn_AT`, `de_AT`, `de_Latn`, `de`), and
/// skips one that is empty or not of the key's type. Whether a required key
/// (`Name`, a search entry's `Title`) is there is decided on its base value
/// alone, so metadata valid in one locale is valid in all of them. The base
/// values are what lupdate extracts: a string must hold no control character
/// other than tab and newline, no U+FFFE or U+FFFF and no half of a surrogate
/// pair, and every `Keywords` entry must be a non-empty string.
///
/// `Visibility` is `Always` (the default), `AdvancedOnly` or `SimpleOnly`.
/// `Order` on a page is a whole number and has no default
/// (ModulePageMetadata::order). Use numbers with space between them, such as
/// 10, 20 and 30, so that a page of another module fits between two others
/// and no module has to change.
/// `DividerAfter`, `Group` and `Collapsible` are true or false, and false by
/// default (ModulePageMetadata::group, ModulePageMetadata::collapsible).
/// A module must declare at least one page or one extension. A module with no
/// page has no row in the sidebar while no other module nests under it. The
/// host can then say why it did not load only on the pages it extends and where
/// it lists its modules (ModuleHost::moduleSummaries()). A module that the
/// catalog refuses gets its diagnostic page (ModuleHost::refusedPageId()) in
/// any case. Keys parse() does not know are reported
/// as warnings, not errors, so metadata written for a newer PhosphorControl still loads.
///
/// Anchors match `[A-Za-z0-9][A-Za-z0-9._-]*`, and a search entry's anchor
/// must be one its page lists, or, for an entry with `Extension` in place of
/// `Page`, one its extension lists. `SearchProviders` says the module registers
/// dynamic search providers, so the host loads it the first time the user
/// searches.
struct PHOSPHORCONTROL_EXPORT ModuleMetadata
{
    QString id;
    int apiVersion = 0;
    QString name;
    QString description;
    QString icon;
    /// The category the module's node goes under when it is not nested under
    /// `parent`: when it names none, when that module is not available, or
    /// when nesting under it would close a cycle. Empty, or a category no
    /// module and not the host defines, means `apps`.
    QString category;
    /// Another module's id to nest this module's node under, or empty. When
    /// that module is not available the node goes under `category` instead.
    QString parent;
    int order = 0;
    QStringList keywords;
    /// Read and kept for the module's own use. the host does not load a catalog
    /// by it: the metadata's strings come translated from the module's
    /// TS_FILES (phosphor_add_control_module_metadata()), and the module
    /// installs a translator for its QML itself.
    QString translationDomain;
    /// Optional app version string used to clamp unreleased release notes.
    QString version;
    /// Optional single directory name under `phosphor-works/` for the app's
    /// shared data and state directories (no `/`, `\`, `..`, control characters
    /// or leading `.`).
    QString appDirectory;
    /// Optional relative path under XDG data roots to the app's `whatsnew.json`
    /// file (overrides the default `phosphor-works/<appDirectory>/whatsnew.json`).
    QString releaseNotes;
    /// Optional `https://` base URL for the app's issue tracker (for example
    /// `https://example.org/org/app/issues`).
    QString issuesUrl;
    /// Optional name of the app that the module belongs to, for a module whose
    /// `name` in the sidebar is another one. It is the name of a product, so
    /// it has no translations. See displayAppName().
    QString appName;
    /// Optional SPDX license expression of the app (for example
    /// `GPL-3.0-or-later`). A host shows it where it names the apps.
    QString license;
    /// Optional `https://` URL of the page with the source code of the app.
    QString sourceUrl;
    /// Optional `https://` URL of the documentation of the app.
    QString documentationUrl;
    QList<ModuleCategoryMetadata> categories;
    /// Pre-order: each page is followed by its local descendants, and
    /// siblings keep their declaration order, which is the order the sidebar
    /// shows them in, except for pages in a category that have an `order`.
    QList<ModulePageMetadata> pages;
    QList<ModuleExtensionPointMetadata> extensionPoints;
    QList<ModuleExtensionMetadata> extensions;
    QList<ModuleSearchEntryMetadata> search;
    bool searchProviders = false;
    /// `"Prepare": true` tells ModuleHost to load the plugin binary and run
    /// IControlModulePrepare::prepare() during the pre-load prepare phase of
    /// start(), before any module's registerInto() runs.
    bool prepare = false;
    /// Ordering key for the prepare phase when multiple modules declare
    /// `"Prepare": true`. Lower values run earlier. Ties break by module id.
    int prepareOrder = 0;
    /// Optional legacy page and `page#anchor` alias map declared in metadata
    /// (`"PageAliases"`), available before the module loads.
    QHash<QString, QString> pageAliases;

    /// Parse @p json for @p locale. Every problem is appended to @p errors,
    /// and the metadata is usable only when none was added. What leaves it
    /// usable is appended to @p warnings when it is given: an unknown key or
    /// a search entry of an unknown `Kind`, either of which a newer PhosphorControl may
    /// know, an `Order` on a page with no `Category`, which has no effect,
    /// and a `[<locale>]` variant whose locale is malformed
    /// (`Name[pt-BR]`, `Name[]`), which no locale ever picks. A well-formed
    /// variant no locale lists, such as `Name[no]`, is not reported.
    static ModuleMetadata parse(const QJsonObject& json, const QLocale& locale, QStringList* errors,
                                QStringList* warnings = nullptr);

    /// The name of the app where a host names the apps: `appName`, or `name`
    /// for a module that sets none.
    [[nodiscard]] QString displayAppName() const;

    /// The page with local id @p id, or nullptr.
    [[nodiscard]] const ModulePageMetadata* page(const QString& id) const;
    /// The extension with local id @p id, or nullptr.
    [[nodiscard]] const ModuleExtensionMetadata* extension(const QString& id) const;

    /// The version slot @p slot of the local page @p pageId offers, or 0
    /// when the page has no such slot. `top` and `bottom` always exist,
    /// `before:<a>` and `after:<a>` exist for each of the page's anchors, and
    /// all of them carry the version of the page's `anchors` extension point
    /// (1 when it declares none). A named slot carries its own version. A
    /// group page has no slot, since it shows no page.
    /// PageHost places `top` and `bottom` around every page. The page's own
    /// QML places the anchor and named slots, each with a ExtensionSlot.
    [[nodiscard]] int slotVersion(const QString& pageId, const QString& slot) const;
};

} // namespace PhosphorControl
