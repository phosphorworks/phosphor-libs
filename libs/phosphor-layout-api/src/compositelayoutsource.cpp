// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayoutApi/CompositeLayoutSource.h>

#include <QVarLengthArray>

#include <algorithm>
#include <utility>

namespace PhosphorLayout {

namespace {

void disconnectAll(const QVector<QMetaObject::Connection>& changed, const QVector<QMetaObject::Connection>& destroyed)
{
    for (const QMetaObject::Connection& conn : changed) {
        QObject::disconnect(conn);
    }
    for (const QMetaObject::Connection& conn : destroyed) {
        QObject::disconnect(conn);
    }
}

} // namespace

CompositeLayoutSource::CompositeLayoutSource(QObject* parent)
    : ILayoutSource(parent)
{
}

CompositeLayoutSource::~CompositeLayoutSource() = default;

void CompositeLayoutSource::appendConnectedSource(ILayoutSource* source)
{
    // Connect both signals before appending so connectNotify() never observes
    // m_sources and the connection arrays at mismatched lengths.
    QMetaObject::Connection changed =
        connect(source, &ILayoutSource::contentsChanged, this, &ILayoutSource::contentsChanged);
    // Auto-drop the entry if the caller deletes the source without calling
    // removeSource() first. The object is a plain QObject at this point, so
    // the slot compares the stored pointers with its captured copy. A
    // conversion of a stored ILayoutSource* to QObject* would be undefined
    // behavior for the pointer of the dying object.
    QMetaObject::Connection destroyed = connect(source, &QObject::destroyed, this, [this, source]() {
        bool removed = false;
        for (qsizetype i = m_sources.size() - 1; i >= 0; --i) {
            if (m_sources.at(i) == source) {
                m_sources.removeAt(i);
                m_changedConnections.removeAt(i);
                m_destroyedConnections.removeAt(i);
                removed = true;
            }
        }
        if (removed) {
            Q_EMIT contentsChanged();
        }
    });
    m_sources.append(source);
    m_changedConnections.append(changed);
    m_destroyedConnections.append(destroyed);
}

void CompositeLayoutSource::addSource(ILayoutSource* source)
{
    if (!source || m_sources.contains(source)) {
        return;
    }
    appendConnectedSource(source);
    Q_EMIT contentsChanged();
}

void CompositeLayoutSource::removeSource(ILayoutSource* source)
{
    if (!source) {
        return;
    }
    const qsizetype idx = m_sources.indexOf(source);
    if (idx < 0) {
        return;
    }
    // Extract handles and remove from all three arrays before disconnecting so
    // any re-entrant call from disconnectNotify() sees consistent state.
    m_sources.removeAt(idx);
    const QMetaObject::Connection changed = m_changedConnections.takeAt(idx);
    const QMetaObject::Connection destroyed = m_destroyedConnections.takeAt(idx);
    QObject::disconnect(changed);
    QObject::disconnect(destroyed);
    Q_EMIT contentsChanged();
}

void CompositeLayoutSource::setSources(QVector<ILayoutSource*> sources)
{
    // Filter up to 8 deduplicated non-null sources on the stack, spilling to
    // heap storage past 8 sources, so a no-op call allocates nothing.
    QVarLengthArray<ILayoutSource*, 8> filtered;
    for (ILayoutSource* source : std::as_const(sources)) {
        if (!source || std::find(filtered.cbegin(), filtered.cend(), source) != filtered.cend()) {
            continue;
        }
        filtered.append(source);
    }
    if (filtered.size() == m_sources.size() && std::equal(filtered.cbegin(), filtered.cend(), m_sources.cbegin())) {
        return;
    }

    // Move out old connection handles and clear m_sources before disconnecting
    // so disconnectNotify() cannot observe stale entries.
    const QVector<QMetaObject::Connection> oldChanged = std::exchange(m_changedConnections, {});
    const QVector<QMetaObject::Connection> oldDestroyed = std::exchange(m_destroyedConnections, {});
    m_sources.clear();
    disconnectAll(oldChanged, oldDestroyed);

    m_sources.reserve(filtered.size());
    m_changedConnections.reserve(filtered.size());
    m_destroyedConnections.reserve(filtered.size());
    for (ILayoutSource* source : filtered) {
        appendConnectedSource(source);
    }
    Q_EMIT contentsChanged();
}

void CompositeLayoutSource::clearSources()
{
    if (m_sources.isEmpty()) {
        return;
    }
    const QVector<QMetaObject::Connection> oldChanged = std::exchange(m_changedConnections, {});
    const QVector<QMetaObject::Connection> oldDestroyed = std::exchange(m_destroyedConnections, {});
    m_sources.clear();
    disconnectAll(oldChanged, oldDestroyed);
    Q_EMIT contentsChanged();
}

void CompositeLayoutSource::clearSourcesSilent()
{
    // Mirror clearSources() without emitting contentsChanged() for teardown
    // paths where observers may already be destroying.
    if (m_sources.isEmpty()) {
        return;
    }
    const QVector<QMetaObject::Connection> oldChanged = std::exchange(m_changedConnections, {});
    const QVector<QMetaObject::Connection> oldDestroyed = std::exchange(m_destroyedConnections, {});
    m_sources.clear();
    disconnectAll(oldChanged, oldDestroyed);
}

QVector<LayoutPreview> CompositeLayoutSource::availableLayouts() const
{
    if (m_sources.isEmpty()) {
        return {};
    }
    if (m_sources.size() == 1) {
        ILayoutSource* only = m_sources.at(0);
        return only ? only->availableLayouts() : QVector<LayoutPreview>{};
    }
    QVector<LayoutPreview> result;
    for (ILayoutSource* source : m_sources) {
        if (!source) {
            continue;
        }
        QVector<LayoutPreview> previews = source->availableLayouts();
        if (previews.isEmpty()) {
            continue;
        }
        result.reserve(result.size() + previews.size());
        if (previews.isDetached()) {
            for (LayoutPreview& preview : previews) {
                result.append(std::move(preview));
            }
        } else {
            for (const LayoutPreview& preview : std::as_const(previews)) {
                result.append(preview);
            }
        }
    }
    return result;
}

LayoutPreview CompositeLayoutSource::previewAt(const QString& id, int windowCount, const QSize& canvas)
{
    if (id.isEmpty()) {
        return {};
    }
    for (ILayoutSource* source : m_sources) {
        if (!source) {
            continue;
        }
        LayoutPreview preview = source->previewAt(id, windowCount, canvas);
        if (!preview.id.isEmpty()) {
            return preview;
        }
    }
    return {};
}

} // namespace PhosphorLayout
