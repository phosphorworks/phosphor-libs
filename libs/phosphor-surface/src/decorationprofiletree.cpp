// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurface/DecorationProfileTree.h>

#include <PhosphorSurface/DecorationSurfaceRegistry.h>

#include <QJsonArray>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QStringView>
#include <QVarLengthArray>

namespace PhosphorSurfaceShaders {

namespace {

Q_LOGGING_CATEGORY(lcDecorationTree, "phosphorsurfaceshaders.decorationtree")

// Tree serialization keys, hoisted so toJson / fromJson share one source of
// truth (mirroring DecorationProfile::JsonField*) — a future rename touches
// one place instead of two unguarded literals that must be kept in lockstep.
constexpr auto kJsonFieldBaseline = "baseline";
constexpr auto kJsonFieldOverrides = "overrides";
constexpr auto kJsonFieldPath = "path";
constexpr auto kJsonFieldProfile = "profile";

// Stack capacity for ancestor walks before spilling to heap allocation.
// Surface paths have 1 to 4 dot segments in practice.
constexpr qsizetype kWalkStackCapacity = 8;

/// Collect ancestor prefix lengths of @p path from shallowest to deepest
/// (e.g. "a.b.c" -> {1, 3, 5}), matching repeated decorationParentPath() walks.
void collectPrefixLengths(QStringView path, QVarLengthArray<qsizetype, kWalkStackCapacity>& out)
{
    out.clear();
    if (path.isEmpty()) {
        return;
    }
    qsizetype pos = 0;
    while ((pos = path.indexOf(QLatin1Char('.'), pos)) >= 0) {
        if (pos > 0) {
            out.append(pos);
        }
        ++pos;
    }
    out.append(path.size());
}

using ProfileWalk = QVarLengthArray<const DecorationProfile*, kWalkStackCapacity>;

template<typename MemberPtr>
bool fieldEngagedInWalk(const ProfileWalk& walk, MemberPtr member)
{
    for (const DecorationProfile* profile : walk) {
        if (((*profile).*member).has_value()) {
            return true;
        }
    }
    return false;
}

bool walkHasAnyPinnedPreset(const ProfileWalk& walk)
{
    for (const DecorationProfile* profile : walk) {
        if (!profile->presetIds || profile->presetIds->isEmpty()) {
            continue;
        }
        for (auto it = profile->presetIds->constBegin(); it != profile->presetIds->constEnd(); ++it) {
            if (!it.value().toString().isEmpty()) {
                return true;
            }
        }
    }
    return false;
}

bool isPackPinnedInWalk(const ProfileWalk& walk, const QString& packId)
{
    for (const DecorationProfile* profile : walk) {
        if (!profile->presetIds) {
            continue;
        }
        const auto it = profile->presetIds->constFind(packId);
        if (it != profile->presetIds->constEnd() && !it->toString().isEmpty()) {
            return true;
        }
    }
    return false;
}

/// @p seedParams with every pack that @p walk pins a non-empty preset on
/// removed, or nullopt when that leaves nothing to inject. Avoids allocating a
/// QSet on the common path where no preset is pinned on the walk.
std::optional<QVariantMap> seedParamsExcludingPinned(const std::optional<QVariantMap>& seedParams,
                                                     const ProfileWalk& walk)
{
    if (!seedParams) {
        return std::nullopt;
    }
    if (!walkHasAnyPinnedPreset(walk)) {
        return seedParams;
    }
    QVariantMap kept;
    for (auto it = seedParams->constBegin(); it != seedParams->constEnd(); ++it) {
        if (!isPackPinnedInWalk(walk, it.key())) {
            kept.insert(it.key(), it.value());
        }
    }
    if (kept.isEmpty()) {
        return std::nullopt;
    }
    return kept;
}

} // namespace

// ═══════════════════════════════════════════════════════════════════════════════
// Lookup
// ═══════════════════════════════════════════════════════════════════════════════

DecorationProfile DecorationProfileTree::resolve(const QString& surfacePath) const
{
    // Baseline-isolated subtrees (shell.*) start from an empty profile: the
    // baseline is the user's look for surfaces WE own, and a foreign shell
    // surface must stay undecorated until a chain is engaged in its own
    // subtree. See decorationPathIsBaselineIsolated.
    DecorationProfile effective =
        decorationPathIsBaselineIsolated(surfacePath) ? DecorationProfile{} : m_store.baseline();

    if (m_store.hasOverrides() && !surfacePath.isEmpty()) {
        QVarLengthArray<qsizetype, kWalkStackCapacity> prefixLengths;
        collectPrefixLengths(surfacePath, prefixLengths);
        const qsizetype fullLen = surfacePath.size();
        for (const qsizetype len : prefixLengths) {
            const DecorationProfile* own = (len == fullLen)
                ? m_store.findOverride(surfacePath)
                : m_store.findOverride(QString::fromRawData(surfacePath.constData(), len));
            if (own) {
                DecorationProfile::overlay(effective, *own);
            }
        }
    }

    if (!effective.chain) {
        effective.chain.emplace();
    }
    if (!effective.parameters) {
        effective.parameters.emplace();
    }
    if (!effective.disabledPacks) {
        effective.disabledPacks.emplace();
    }
    if (!effective.presetIds) {
        effective.presetIds.emplace();
    }
    return effective;
}

DecorationProfileTree DecorationProfileTree::withSeedDefaults(const DecorationProfileTree& seeds) const
{
    // Collect the walk-up profiles for @p surfacePath in *this once per seed
    // path. The four field gates and preset-pin filter reuse that list instead
    // of repeating lookups and isolation checks.
    const auto collectWalk = [this](const QString& surfacePath, bool isolated, ProfileWalk& walk) {
        walk.clear();
        if (!isolated) {
            walk.append(&m_store.baseline());
        }
        if (!m_store.hasOverrides() || surfacePath.isEmpty()) {
            return;
        }
        QVarLengthArray<qsizetype, kWalkStackCapacity> prefixLengths;
        collectPrefixLengths(surfacePath, prefixLengths);
        const qsizetype fullLen = surfacePath.size();
        for (const qsizetype len : prefixLengths) {
            const DecorationProfile* at = (len == fullLen)
                ? m_store.findOverride(surfacePath)
                : m_store.findOverride(QString::fromRawData(surfacePath.constData(), len));
            if (at) {
                walk.append(at);
            }
        }
    };

    DecorationProfileTree merged = *this;
    ProfileWalk walk;

    // Baseline: empty path's walk collapses to this tree's baseline alone.
    const DecorationProfile& ownBaseline = m_store.baseline();
    const bool baselineHasChain = ownBaseline.chain.has_value();
    if (!baselineHasChain) {
        walk.append(&ownBaseline);
        const DecorationProfile& seedBaseline = seeds.m_store.baseline();
        DecorationProfile baseline = merged.m_store.baseline();
        bool changed = false;
        if (seedBaseline.chain) {
            baseline.chain = seedBaseline.chain;
            changed = true;
        }
        // A user-pinned preset blocks the seed's PARAMETERS for THAT PACK. The flatten
        // treats every entry in `parameters` as the delta set, so a seed's hard-coded
        // values would pin over the preset the user just chose — keep-equal-deltas is
        // the right rule for values the user typed, and these are values the user never
        // typed. Per pack, so the seed's tuning for the OTHER layers still lands.
        if (seedBaseline.parameters && !ownBaseline.parameters.has_value()) {
            if (auto injected = seedParamsExcludingPinned(seedBaseline.parameters, walk)) {
                baseline.parameters = std::move(injected);
                changed = true;
            }
        }
        if (seedBaseline.presetIds && !ownBaseline.presetIds.has_value()) {
            baseline.presetIds = seedBaseline.presetIds;
            changed = true;
        }
        if (seedBaseline.disabledPacks && !ownBaseline.disabledPacks.has_value()) {
            baseline.disabledPacks = seedBaseline.disabledPacks;
            changed = true;
        }
        if (changed) {
            merged.m_store.setBaseline(baseline);
        }
    }

    for (const QString& path : seeds.m_store.keys()) {
        // Master gate: an engaged chain at the path or any ancestor blocks the
        // whole seed for this path. The walk reads *this, not `merged`, so an
        // already-injected sibling seed never blocks another seed path.
        const bool isolated = decorationPathIsBaselineIsolated(path);
        if (!isolated && baselineHasChain) {
            continue;
        }
        collectWalk(path, isolated, walk);
        if (fieldEngagedInWalk(walk, &DecorationProfile::chain)) {
            continue;
        }
        const DecorationProfile* seed = seeds.m_store.findOverride(path);
        if (!seed) {
            continue;
        }
        const DecorationProfile* existing = merged.m_store.findOverride(path);
        DecorationProfile target = existing ? *existing : DecorationProfile{};
        bool changed = false;
        // The chain slot at `path` is unengaged (the master gate covers the
        // path itself), so a seed chain always lands here.
        if (seed->chain) {
            target.chain = seed->chain;
            changed = true;
        }
        // A pinned preset blocks the seed's parameters for that pack here too, for the
        // reason the baseline block above gives.
        if (seed->parameters && !fieldEngagedInWalk(walk, &DecorationProfile::parameters)) {
            if (auto injected = seedParamsExcludingPinned(seed->parameters, walk)) {
                target.parameters = std::move(injected);
                changed = true;
            }
        }
        if (seed->presetIds && !fieldEngagedInWalk(walk, &DecorationProfile::presetIds)) {
            target.presetIds = seed->presetIds;
            changed = true;
        }
        if (seed->disabledPacks && !fieldEngagedInWalk(walk, &DecorationProfile::disabledPacks)) {
            target.disabledPacks = seed->disabledPacks;
            changed = true;
        }
        if (changed) {
            merged.setOverride(path, target);
        }
    }

    return merged;
}

DecorationProfile DecorationProfileTree::directOverride(const QString& surfacePath) const
{
    return m_store.directOverride(surfacePath);
}

bool DecorationProfileTree::hasOverride(const QString& surfacePath) const
{
    return m_store.hasOverride(surfacePath);
}

QStringList DecorationProfileTree::overriddenPaths() const
{
    return m_store.keys();
}

// ═══════════════════════════════════════════════════════════════════════════════
// Mutation
// ═══════════════════════════════════════════════════════════════════════════════

void DecorationProfileTree::setOverride(const QString& surfacePath, const DecorationProfile& profile)
{
    // The empty-path refusal lives in PathKeyedOverrides now. All four trees
    // guarded it separately, each for the same reason: the empty string is how
    // they spell "the baseline".
    m_store.setOverride(surfacePath, profile);
}

bool DecorationProfileTree::clearOverride(const QString& surfacePath)
{
    return m_store.clearOverride(surfacePath);
}

void DecorationProfileTree::clearAllOverrides()
{
    m_store.clearAllOverrides();
}

void DecorationProfileTree::setBaseline(const DecorationProfile& profile)
{
    m_store.setBaseline(profile);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Serialization
// ═══════════════════════════════════════════════════════════════════════════════

QJsonObject DecorationProfileTree::toJson() const
{
    QJsonObject root;
    root.insert(QLatin1String(kJsonFieldBaseline), m_store.baseline().toJson());

    // The ARRAY form, same as the animation tree and for the same reason: the
    // order is observable on the wire, which is why it is part of identity below.
    // The ordered walk and the desync guard that used to sit here now live in
    // PathKeyedOverrides, which is where all four trees had written them out.
    QJsonArray overrides;
    m_store.forEachInOrder([&overrides](const QString& path, const DecorationProfile& profile) {
        QJsonObject entry;
        entry.insert(QLatin1String(kJsonFieldPath), path);
        entry.insert(QLatin1String(kJsonFieldProfile), profile.toJson());
        overrides.append(entry);
    });
    root.insert(QLatin1String(kJsonFieldOverrides), overrides);

    return root;
}

DecorationProfileTree DecorationProfileTree::fromJson(const QJsonObject& obj)
{
    DecorationProfileTree tree;

    if (obj.contains(QLatin1String(kJsonFieldBaseline)))
        tree.m_store.setBaseline(DecorationProfile::fromJson(obj.value(QLatin1String(kJsonFieldBaseline)).toObject()));

    const QJsonArray arr = obj.value(QLatin1String(kJsonFieldOverrides)).toArray();
    for (const QJsonValue& v : arr) {
        const QJsonObject entry = v.toObject();
        const QString path = entry.value(QLatin1String(kJsonFieldPath)).toString();
        if (path.isEmpty())
            continue;
        // Defense-in-depth at the persistence boundary: drop overrides for paths
        // that name no decorable surface (junk / a path retired in a newer
        // version). The drop is DESTRUCTIVE at the next save: toJson writes
        // only the surviving entries, so once any decoration setting is
        // touched the dropped override is gone from the stored config too —
        // consistent with the project's no-ad-hoc-back-compat rule (old
        // values silently drop), but worth a diagnostic for the hand-editing
        // case (the likeliest mistype is the wire token `appletpopup` for the
        // camelCase leaf `shell.appletPopup`). Pack ids are intentionally NOT
        // validated here — the registry
        // loads packs asynchronously and is the catalog, not the gate, so an
        // override for a not-yet-loaded pack must survive and resolve to a no-op
        // at render time rather than be silently dropped on load. The settings
        // UI (DecorationPageController) remains the primary path validator.
        // qCDebug, not qCWarning: this parser runs on EVERY read of the
        // stored blob (the settings getters carry no parse cache), so a bad
        // path in a hand-edited config would repeat a warning for the life of
        // the session rather than fire once at load.
        if (!decorationSurfaceSupported(path)) {
            qCDebug(lcDecorationTree) << "Dropping decoration override for unsupported surface path" << path
                                      << "- it is removed from the stored configuration on the next save";
            continue;
        }
        // setOverride de-dups: a malformed file with duplicate entries for the
        // same path resolves to last-value-wins (keeping the first-seen position),
        // and the next save() normalizes it back to a single entry.
        tree.setOverride(path, DecorationProfile::fromJson(entry.value(QLatin1String(kJsonFieldProfile)).toObject()));
    }

    return tree;
}

// ═══════════════════════════════════════════════════════════════════════════════
// Equality
// ═══════════════════════════════════════════════════════════════════════════════

bool DecorationProfileTree::operator==(const DecorationProfileTree& other) const
{
    // Order-SENSITIVE, like both animation trees' and unlike the overlay tree's:
    // this tree's overrides are an array on the wire, so their order is part of
    // the value. The settings setter works around that with its own
    // order-insensitive merged compare, which is why that helper exists there.
    return m_store.sameBaseline(other.m_store) && m_store.sameKeyOrder(other.m_store)
        && m_store.sameOverrides(other.m_store);
}

} // namespace PhosphorSurfaceShaders
