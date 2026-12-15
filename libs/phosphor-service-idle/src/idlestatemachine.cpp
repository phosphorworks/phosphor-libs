// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "idlestatemachine.h"

#include <QPointer>

#include <algorithm>
#include <utility>

namespace PhosphorServiceIdle {

IdleStateMachine::IdleStateMachine(IdleSourceFactory factory, QObject* parent)
    : IdleStateMachine(std::move(factory), nullptr, parent)
{
}

IdleStateMachine::IdleStateMachine(IdleSourceFactory factory, IdleStore* externalStore, QObject* parent)
    : QObject(parent)
    , m_factory(std::move(factory))
    , m_store(externalStore ? externalStore : &m_ownedStore)
{
}

IdleStateMachine::~IdleStateMachine()
{
    clearSources();
}

void IdleStateMachine::clearSources()
{
    std::vector<IIdleSource::Ptr> oldSources;
    oldSources.swap(m_sources);
    for (const IIdleSource::Ptr& source : oldSources) {
        if (source) {
            source->disconnect(this);
        }
    }
    oldSources.clear();
}

void IdleStateMachine::emitCurrentStageChanged()
{
    ++m_stageChangedEmitCount;
    Q_EMIT currentStageChanged();
}

void IdleStateMachine::setStages(const QList<IdleStage>& stages)
{
    const QPointer<IdleStateMachine> selfGuard(this);
    m_scratchSpecs.clear();
    m_scratchSpecs.reserve(static_cast<size_t>(stages.size()));
    for (const IdleStage& stage : stages) {
        m_scratchSpecs.push_back(IdleStageSpec{stage.name, static_cast<int64_t>(stage.timeout.count())});
    }
    std::vector<IdleStageSpec> specs;
    specs.swap(m_scratchSpecs);
    setStageSpecs(std::span<const IdleStageSpec>(specs));
    if (selfGuard && specs.capacity() > m_scratchSpecs.capacity()) {
        specs.clear();
        m_scratchSpecs.swap(specs);
    }
}

void IdleStateMachine::setStageSpecs(std::span<const IdleStageSpec> stages)
{
    const QPointer<IdleStateMachine> selfGuard(this);
    const IdleTransition tx = m_store->setStages(stages);
    if (!tx.accepted) {
        return;
    }

    rebuild(tx);
    if (selfGuard && m_store->stageRevision() == tx.stageRevision) {
        Q_EMIT stagesChanged();
    }
}

bool IdleStateMachine::isArmed() const
{
    // INHIBITED is not FAILED. An inhibition tears the sources down on purpose
    // (rebuild() creates none while monitoring is off).
    if (!m_store->isMonitoringEnabled()) {
        return true;
    }
    if (m_store->stageCount() <= 0 || m_sources.size() != static_cast<size_t>(m_store->stageCount())) {
        return false;
    }
    return std::all_of(m_sources.cbegin(), m_sources.cend(), [](const IIdleSource::Ptr& source) {
        return source && source->isArmed();
    });
}

QList<IdleStage> IdleStateMachine::stages() const
{
    const auto names = m_store->stageNames();
    const auto timeouts = m_store->stageTimeoutsMs();
    QList<IdleStage> result;
    result.reserve(static_cast<qsizetype>(names.size()));
    for (size_t i = 0; i < names.size(); ++i) {
        result.push_back(IdleStage{names[i], std::chrono::milliseconds(timeouts[i])});
    }
    return result;
}

int IdleStateMachine::currentStage() const
{
    return m_store->currentStage();
}

bool IdleStateMachine::isIdle() const
{
    return m_store->isIdle();
}

QString IdleStateMachine::currentStageName() const
{
    return m_store->currentStageName();
}

void IdleStateMachine::setMonitoringEnabled(bool enabled)
{
    const IdleTransition tx = m_store->setMonitoringEnabled(enabled);
    if (!tx.accepted) {
        return;
    }
    rebuild(tx);
}

bool IdleStateMachine::isMonitoringEnabled() const
{
    return m_store->isMonitoringEnabled();
}

void IdleStateMachine::rebuild(const IdleTransition& tx)
{
    const QPointer<IdleStateMachine> selfGuard(this);
    const uint64_t generation = tx.ladderGeneration;
    const uint64_t stageChangedBefore = m_stageChangedEmitCount;

    // Disconnect and destroy old sources via a local swap so source destructors
    // cannot emit back into this machine or touch m_sources mid-teardown.
    clearSources();
    if (!selfGuard || m_store->ladderGeneration() != generation) {
        if (tx.resumed && selfGuard && m_stageChangedEmitCount == stageChangedBefore) {
            emitCurrentStageChanged();
        }
        return;
    }

    // While monitoring is disabled (idle is inhibited) no sources are armed, so
    // the compositor delivers no idle notifications.
    if (m_store->isMonitoringEnabled() && m_factory) {
        const size_t count = static_cast<size_t>(m_store->stageCount());
        m_sources.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            const int stageIndex = static_cast<int>(i);
            const auto timeout = std::chrono::milliseconds(m_store->stageTimeoutsMs()[i]);
            IIdleSource::Ptr source = m_factory();
            if (!selfGuard || m_store->ladderGeneration() != generation) {
                if (tx.resumed && selfGuard && m_stageChangedEmitCount == stageChangedBefore) {
                    emitCurrentStageChanged();
                }
                return;
            }
            if (!source) {
                continue;
            }
            source->setTimeout(timeout);
            if (!selfGuard || m_store->ladderGeneration() != generation) {
                if (tx.resumed && selfGuard && m_stageChangedEmitCount == stageChangedBefore) {
                    emitCurrentStageChanged();
                }
                return;
            }
            connect(source.get(), &IIdleSource::idled, this, [this, generation, stageIndex] {
                onSourceIdled(generation, stageIndex);
            });
            connect(source.get(), &IIdleSource::resumed, this, [this, generation] {
                onSourceResumed(generation);
            });
            m_sources.push_back(std::move(source));
        }
    }

    // Rebuilding clears any prior idle state: the new sources all start active.
    if (tx.resumed && selfGuard && m_store->ladderGeneration() == generation) {
        Q_EMIT resumed();
        if (selfGuard && m_stageChangedEmitCount == stageChangedBefore) {
            emitCurrentStageChanged();
        }
    }
}

void IdleStateMachine::onSourceIdled(uint64_t ladderGeneration, int stageIndex)
{
    const QPointer<IdleStateMachine> selfGuard(this);
    const IdleTransition tx = m_store->onStageIdled(ladderGeneration, stageIndex);
    if (!tx.accepted) {
        return;
    }
    const uint64_t stageChangedBefore = m_stageChangedEmitCount;
    Q_EMIT idled(tx.currentStage);
    if (selfGuard && m_stageChangedEmitCount == stageChangedBefore) {
        emitCurrentStageChanged();
    }
}

void IdleStateMachine::onSourceResumed(uint64_t ladderGeneration)
{
    const QPointer<IdleStateMachine> selfGuard(this);
    const IdleTransition tx = m_store->onResumed(ladderGeneration);
    if (!tx.accepted) {
        return;
    }
    const uint64_t stageChangedBefore = m_stageChangedEmitCount;
    Q_EMIT resumed();
    if (selfGuard && m_stageChangedEmitCount == stageChangedBefore) {
        emitCurrentStageChanged();
    }
}

} // namespace PhosphorServiceIdle
