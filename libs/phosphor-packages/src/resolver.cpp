// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPackages/Resolver.h>

#include <algorithm>
#include <utility>

namespace PhosphorPackages {

namespace {
constexpr int MaxRounds = 32;

struct Want
{
    Source source;
    QList<std::pair<VersionRange, QString>> ranges; ///< each with who asks; empty: the user
    QStringList requiredBy;
    QString range; ///< the user's

    bool accepts(const Version& version) const
    {
        return std::all_of(ranges.cbegin(), ranges.cend(), [&](const auto& r) {
            return r.first.contains(version);
        });
    }
    QString describe() const
    {
        QStringList parts;
        for (const auto& [range, by] : ranges)
            parts << QStringLiteral("%1 (%2)").arg(
                range.toString(), by.isEmpty() ? QStringLiteral("asked for") : QStringLiteral("required by ") + by);
        return parts.join(QStringLiteral(", "));
    }
};
} // namespace

Catalog::~Catalog() = default;

QString Catalog::indexSource(const QString& id, const Source* dependent, const QString& dependentId, QString& spec)
{
    spec.clear();
    if (dependent)
        return QStringLiteral("%1 requires %2 with no source, and no package index is set up to find one")
            .arg(dependentId, id);
    return QStringLiteral("%1 names no source, and no package index is set up to find one").arg(id);
}

QString resolve(const QList<Requirement>& roots, Catalog& catalog, const QMap<QString, Resolved>& seed, int maxPackages,
                QMap<QString, Resolved>& out)
{
    out.clear();
    QMap<QString, Resolved> chosen = seed;
    // The ranges of the round before, for each ID. A range that a package
    // adds after its ID was chosen is known in the next round when the ID
    // is chosen again.
    QMap<QString, QList<VersionRange>> earlier;
    for (int round = 0; round < MaxRounds; ++round) {
        QMap<QString, Want> wants;
        QStringList queue;
        bool changed = false;
        const auto require = [&](const Requirement& r) -> QString {
            QString spec = r.source;
            if (spec.isEmpty()) {
                // The catalog's message names the dependent.
                const auto by = r.requiredBy.isEmpty() ? chosen.cend() : chosen.constFind(r.requiredBy);
                if (const QString why =
                        catalog.indexSource(r.id, by == chosen.cend() ? nullptr : &by->source, r.requiredBy, spec);
                    !why.isEmpty())
                    return why;
            }
            QString why;
            const auto source = Source::parse(spec, &why);
            if (!source)
                return r.requiredBy.isEmpty() ? why : QStringLiteral("%1 requires %2: %3").arg(r.requiredBy, r.id, why);
            // A package from the network names no file on this computer.
            if (!r.requiredBy.isEmpty() && source->local() && !chosen.value(r.requiredBy).source.local())
                return QStringLiteral(
                           "%1 requires %2 from a local file, %3, but only a package from a local file can "
                           "do that")
                    .arg(r.requiredBy, r.id, source->spec);
            auto it = wants.find(r.id);
            if (it == wants.end()) {
                it = wants.insert(r.id, Want{*source, {}, {}, {}});
                queue.append(r.id);
            } else if (!it->source.sameAs(*source)) {
                return QStringLiteral("%1 has two sources: %2 and %3. A package ID has one source")
                    .arg(r.id, it->source.spec, source->spec);
            }
            it->ranges.append({r.range, r.requiredBy});
            if (r.requiredBy.isEmpty())
                it->range = r.range.toString();
            else if (!it->requiredBy.contains(r.requiredBy))
                it->requiredBy.append(r.requiredBy);
            return {};
        };
        for (const Requirement& root : roots) {
            if (const QString why = require(root); !why.isEmpty())
                return why;
        }
        qsizetype queueHead = 0;
        while (queueHead < queue.size()) {
            const QString id = queue.at(queueHead++);
            const Want& want = wants[id];
            auto it = chosen.find(id);
            if (it == chosen.end() || !it->source.sameAs(want.source) || !want.accepts(it->candidate.version)) {
                QList<Candidate> candidates;
                if (const QString why = catalog.versions(want.source, candidates); !why.isEmpty())
                    return QStringLiteral("%1: %2").arg(id, why);
                // The highest version in the ranges known now and in the
                // round before, else in the ranges known now.
                const QList<VersionRange> before = earlier.value(id);
                std::optional<Candidate> best;
                for (const bool withEarlier : {true, false}) {
                    for (const Candidate& c : std::as_const(candidates)) {
                        const bool inEarlier =
                            !withEarlier || std::all_of(before.cbegin(), before.cend(), [&](const VersionRange& r) {
                                return r.contains(c.version);
                            });
                        if (inEarlier && want.accepts(c.version) && (!best || c.version > best->version))
                            best = c;
                    }
                    if (best)
                        break;
                }
                if (!best)
                    return QStringLiteral("no version of %1 from %2 is in %3")
                        .arg(id, want.source.spec, want.describe());
                Resolved resolved{id, want.source, *best, {}, {}, {}};
                if (const QString why = catalog.manifest(want.source, resolved.candidate, resolved.manifest);
                    !why.isEmpty())
                    return QStringLiteral("%1 %2: %3").arg(id, best->version.toString(), why);
                if (resolved.manifest.id != id)
                    return QStringLiteral("%1 holds the package %2, not %3")
                        .arg(want.source.spec, resolved.manifest.id, id);
                if (resolved.manifest.version != resolved.candidate.version)
                    return QStringLiteral("the tag %1 of %2 holds the version %3")
                        .arg(resolved.candidate.version.tag(), want.source.spec, resolved.manifest.version.toString());
                it = chosen.insert(id, resolved);
                changed = true;
            }
            for (const Dependency& dep : std::as_const(it->manifest.dependencies)) {
                if (dep.vendored())
                    continue;
                if (const QString why = require({dep.id, dep.source, dep.range, id}); !why.isEmpty())
                    return why;
            }
            if (wants.size() > maxPackages)
                return QStringLiteral("the packages need more than %1 packages").arg(maxPackages);
        }
        // With every requirement known: a range that came after its ID was
        // chosen can reject the choice, which the next round makes again.
        earlier.clear();
        for (auto it = chosen.begin(); it != chosen.end();) {
            const auto want = wants.constFind(it.key());
            if (want == wants.cend()) {
                it = chosen.erase(it);
                changed = true;
                continue;
            }
            for (const auto& [range, by] : want->ranges)
                earlier[it.key()].append(range);
            if (!want->accepts(it->candidate.version)) {
                it = chosen.erase(it);
                changed = true;
                continue;
            }
            if (!want->requiredBy.isEmpty() && it->manifest.kind != Manifest::Kind::Library)
                return QStringLiteral("%1 requires %2, which is not a library").arg(want->requiredBy.first(), it.key());
            it->requiredBy = want->requiredBy;
            std::sort(it->requiredBy.begin(), it->requiredBy.end());
            it->range = want->range;
            ++it;
        }
        if (!changed) {
            out = std::move(chosen);
            return {};
        }
    }
    return QStringLiteral("the ranges of the packages do not settle on one version of each ID");
}

} // namespace PhosphorPackages
