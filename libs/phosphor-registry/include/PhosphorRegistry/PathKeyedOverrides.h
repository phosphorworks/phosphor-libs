// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QStringView>

namespace PhosphorRegistry {

/**
 * @brief A baseline payload plus keyed overrides, in insertion order.
 *
 * The container the shader-assignment trees each re-derived: a global baseline,
 * a map of per-key overrides, the order they were added in, and the handful of
 * mutators and accessors over both. All FOUR assignment trees hold one of these now
 * and forward to it: `PhosphorAnimationShaders::ShaderProfileTree`,
 * `PhosphorSurfaceShaders::DecorationProfileTree`, an app's overlay shader tree
 * and `PhosphorAnimation::ProfileTree`, the motion tree, which was the last to
 * convert.
 *
 * ## What this deliberately does NOT do
 *
 * It is not an attempt to make the four assignment trees named above one TYPE. They
 * genuinely differ in key space (dot-paths against layout UUIDs), inheritance
 * model (a full walk-up against a single override-or-baseline step), payload
 * shape (per-field optionals against a plain struct) and parse dependency, and
 * collapsing those would force optionals onto a payload that deliberately has
 * none or cost the others their per-field inheritance. So `resolve()`, the seed
 * overlay, key normalization and equality stay with each tree, where the
 * differences live.
 *
 * What was duplicated and should not have been is everything below: four
 * hand-written copies of the same storage, the same `setOverride` /
 * `clearOverride` / `overriddenPaths`, the same insertion-order bookkeeping, the
 * same empty-key guard, the same serialization loop. They had already drifted —
 * one tree dropped its insertion-order list while the other three kept theirs, and
 * the empty-key guard was written out three times — which is the evidence that
 * lifting the CONSTANTS into a shared header while leaving the traversals
 * hand-written was never going to hold. The numbers were not the hard part.
 *
 * ## Insertion order is always tracked
 *
 * Even for a consumer that presents its keys sorted. It is one QStringList of
 * keys, and making it a policy knob would encode the very divergence this exists
 * to remove — a tree that wants sorted output sorts in its own accessor and is
 * free to ignore the order this keeps.
 *
 * @tparam Payload A value type. Needs copy-assignment and `operator==`; the
 *                 owning tree supplies its own `toJson` / `fromJson`, because the
 *                 root object's field names belong to the tree, not here.
 */
template<typename Payload>
class PathKeyedOverrides
{
public:
    // ─────── Baseline ───────

    const Payload& baseline() const
    {
        return m_baseline;
    }

    void setBaseline(const Payload& payload)
    {
        m_baseline = payload;
    }

    // ─────── Overrides ───────

    bool hasOverride(const QString& key) const
    {
        return m_indexByKey.contains(key);
    }

    /// The override stored at @p key, or a default-constructed payload when
    /// there is none. Returning the default rather than asserting is what lets a
    /// caller ask about a key it has not checked.
    Payload directOverride(const QString& key) const
    {
        const auto it = m_indexByKey.constFind(key);
        return it == m_indexByKey.constEnd() ? Payload{} : m_payloads.at(it.value());
    }

    /// A POINTER to the override at @p key, or nullptr when there is none.
    ///
    /// For the walk-up loops, which ask about a key and then read it: one hash
    /// lookup instead of `hasOverride` plus `directOverride`, and no payload copy
    /// per step. A resolve over a four-segment dot-path was paying four extra
    /// lookups and up to sixteen container ref-count operations for an answer it
    /// already had. Not a regression anyone would see — these paths are
    /// event-driven, never per frame — which is exactly why it is worth taking for
    /// free rather than arguing about.
    ///
    /// The pointer is into this container's storage, so it is invalidated by any
    /// mutation. Every caller reads it and moves on within one expression; a caller
    /// that wants to keep the value takes `directOverride` instead.
    const Payload* findOverride(const QString& key) const
    {
        if (m_indexByKey.isEmpty()) {
            return nullptr;
        }
        const auto it = m_indexByKey.constFind(key);
        return it == m_indexByKey.constEnd() ? nullptr : &m_payloads.at(it.value());
    }

    /// Zero-allocation QStringView lookup overload for ancestor prefix walks.
    const Payload* findOverride(QStringView key) const
    {
        if (m_indexByKey.isEmpty() || key.isEmpty()) {
            return nullptr;
        }
        const QString viewKey = QString::fromRawData(key.data(), key.size());
        const auto it = m_indexByKey.constFind(viewKey);
        return it == m_indexByKey.constEnd() ? nullptr : &m_payloads.at(it.value());
    }

    /// Every overridden key, in the order it was first set.
    const QStringList& keys() const
    {
        return m_keys;
    }

    /// Store @p payload at @p key.
    ///
    /// An EMPTY key is refused. Every tree that used this guarded it separately,
    /// and for the same reason: the empty string is how each of them spells "the
    /// baseline", so accepting it as an override key would create an entry that
    /// shadows the baseline it is supposed to BE.
    void setOverride(const QString& key, const Payload& payload)
    {
        if (key.isEmpty()) {
            return;
        }
        const auto it = m_indexByKey.constFind(key);
        if (it != m_indexByKey.constEnd()) {
            m_payloads[it.value()] = payload;
            return;
        }
        const qsizetype idx = m_keys.size();
        m_keys.append(key);
        m_payloads.append(payload);
        m_indexByKey.insert(key, idx);
    }

    /// @return true when an override was actually removed.
    bool clearOverride(const QString& key)
    {
        const auto it = m_indexByKey.find(key);
        if (it == m_indexByKey.end()) {
            return false;
        }
        const qsizetype idx = it.value();
        m_indexByKey.erase(it);
        m_keys.removeAt(idx);
        m_payloads.removeAt(idx);
        for (qsizetype i = idx; i < m_keys.size(); ++i) {
            m_indexByKey[m_keys.at(i)] = i;
        }
        return true;
    }

    void clearAllOverrides()
    {
        m_indexByKey.clear();
        m_keys.clear();
        m_payloads.clear();
    }

    /// True when at least one override is present. Says nothing about the baseline,
    /// which a caller judges with its own payload-specific emptiness test.
    ///
    /// Named positively on purpose. The first spelling was `hasNoOverrides`, and every
    /// caller but one wanted the opposite, so each one read `!hasNoOverrides()`.
    bool hasOverrides() const
    {
        return !m_keys.isEmpty();
    }

    // ─────── Ordered traversal ───────

    /// Invoke `fn(key, payload)` for every override, in insertion order.
    ///
    /// Walks the dense parallel arrays directly with zero hash lookups.
    template<typename Fn>
    void forEachInOrder(Fn fn) const
    {
        const qsizetype count = m_keys.size();
        for (qsizetype i = 0; i < count; ++i) {
            fn(m_keys.at(i), m_payloads.at(i));
        }
    }

    // ─────── Equality pieces ───────
    //
    // Deliberately not an operator==. The trees disagree about whether insertion
    // ORDER is part of identity: the three ARRAY-form trees (the motion and shader
    // trees in phosphor-animation, and the decoration one) compare it, because the
    // order is observable on their wire format; the overlay tree is order-free by
    // construction, because every ordered view it exposes is sorted and its overrides
    // serialize as a key-addressed object. Handing each of them the piece it needs
    // keeps that a stated decision rather than something a shared operator quietly
    // picks for all four.

    bool sameBaseline(const PathKeyedOverrides& other) const
    {
        return m_baseline == other.m_baseline;
    }

    /// Compares the overrides as a SET: same keys, same payloads, order ignored.
    bool sameOverrides(const PathKeyedOverrides& other) const
    {
        const qsizetype count = m_keys.size();
        if (count != other.m_keys.size()) {
            return false;
        }
        for (qsizetype i = 0; i < count; ++i) {
            if (m_keys.at(i) == other.m_keys.at(i)) {
                if (!(m_payloads.at(i) == other.m_payloads.at(i))) {
                    return false;
                }
                continue;
            }
            const auto otherIt = other.m_indexByKey.constFind(m_keys.at(i));
            if (otherIt == other.m_indexByKey.constEnd()
                || !(other.m_payloads.at(otherIt.value()) == m_payloads.at(i))) {
                return false;
            }
        }
        return true;
    }

    bool sameKeyOrder(const PathKeyedOverrides& other) const
    {
        return m_keys == other.m_keys;
    }

private:
    Payload m_baseline;
    QHash<QString, qsizetype> m_indexByKey;
    QStringList m_keys;
    QList<Payload> m_payloads;
};

} // namespace PhosphorRegistry
