// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

// Internal (not installed) multi-stage idle state machine. It composes a ladder
// of single-timeout idle sources (one per stage) over IdleStore into a single
// monotonic state: as inactivity grows, each stage's source fires `idled()` in
// timeout order and advances the current stage; the first `resumed()` from any
// source resets the whole ladder to active. Pure logic over IIdleSource, so it
// is unit-tested with a fake source and no live compositor.

#include <PhosphorServiceIdle/IdleStore.h>

#include "iidlesource.h"

#include <QList>
#include <QObject>
#include <QString>

#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

namespace PhosphorServiceIdle {

/// One step in the idle ladder: a display name and the inactivity timeout at
/// which it fires.
struct IdleStage
{
    QString name;
    std::chrono::milliseconds timeout;

    bool operator==(const IdleStage& other) const = default;
};

class IdleStateMachine : public QObject
{
    Q_OBJECT

public:
    /// @p factory creates a bare idle source per stage; the machine arms each
    /// with its stage timeout. Injected so tests pass a factory of fakes.
    /// When @p externalStore is non-null, the machine shares that IdleStore
    /// (which must outlive the machine); otherwise it owns a local store.
    explicit IdleStateMachine(IdleSourceFactory factory, QObject* parent = nullptr);
    IdleStateMachine(IdleSourceFactory factory, IdleStore* externalStore, QObject* parent = nullptr);
    ~IdleStateMachine() override;

    /// Replace the stage ladder from IdleStage entries.
    void setStages(const QList<IdleStage>& stages);
    /// Replace the stage ladder from flat IdleStageSpec entries.
    void setStageSpecs(std::span<const IdleStageSpec> stages);
    [[nodiscard]] QList<IdleStage> stages() const;

    /// Is anything WRONG with the current ladder? False means some stage could not arm, so
    /// no edge will ever come and a caller gating on idleness is gating on a fact nobody is
    /// reporting. False for an empty ladder too: nothing is watching.
    ///
    /// An INHIBITED machine reports TRUE. Inhibition tears the sources down deliberately, so
    /// "no sources" there means "nothing is supposed to be armed", not "arming failed".
    [[nodiscard]] bool isArmed() const;

    /// 0 when active; otherwise the 1-based index of the deepest stage currently
    /// fired.
    [[nodiscard]] int currentStage() const;
    [[nodiscard]] bool isIdle() const;
    /// Name of the current stage, or an empty string when active.
    [[nodiscard]] QString currentStageName() const;

    /// Arm or disarm idle monitoring. While disabled the sources are torn down
    /// (so the compositor delivers no idle notifications) and the machine reports
    /// active; re-enabling re-arms them. The facade disables monitoring while idle
    /// is inhibited.
    void setMonitoringEnabled(bool enabled);
    [[nodiscard]] bool isMonitoringEnabled() const;

    [[nodiscard]] const IdleStore& store() const noexcept
    {
        return *m_store;
    }

Q_SIGNALS:
    /// The configured stage ladder changed (dropped/sorted form).
    void stagesChanged();
    void currentStageChanged();
    /// Entered idle stage @p stage (1-based).
    void idled(int stage);
    /// Returned to active from any idle stage.
    void resumed();

private:
    void clearSources();
    void emitCurrentStageChanged();
    void rebuild(const IdleTransition& tx);
    void onSourceIdled(uint64_t ladderGeneration, int stageIndex);
    void onSourceResumed(uint64_t ladderGeneration);

    IdleSourceFactory m_factory;
    IdleStore m_ownedStore;
    IdleStore* m_store = nullptr;
    std::vector<IIdleSource::Ptr> m_sources;
    std::vector<IdleStageSpec> m_scratchSpecs;
    uint64_t m_stageChangedEmitCount = 0;
};

} // namespace PhosphorServiceIdle
