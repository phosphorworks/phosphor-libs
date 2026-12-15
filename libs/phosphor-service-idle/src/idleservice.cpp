// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorServiceIdle/IdleService.h>

#include "idlenotifiersource.h"
#include "idlestatemachine.h"

#include <PhosphorWayland/IdleNotifier.h>

#include <QPointer>
#include <QVariantMap>

#include <cstdint>
#include <memory>
#include <vector>

namespace PhosphorServiceIdle {

class IdleService::Private
{
public:
    IdleStore store;
    // The production factory hands the state machine an IdleNotifierSource per
    // stage (an ext-idle-notify-v1 client). Tests of the machine inject fakes
    // directly; the facade always uses the real source.
    IdleStateMachine machine;
    mutable QVariantList cachedStages;
    mutable uint64_t cachedStagesRevision = 0;
    std::vector<IdleStageSpec> scratchStages;
    bool lastNotifiedInhibited = false;

    Private()
        : machine(
              []() -> IIdleSource::Ptr {
                  return std::make_unique<IdleNotifierSource>();
              },
              &store)
    {
    }

    void syncStagesCache() const
    {
        const auto names = store.stageNames();
        const auto timeouts = store.stageTimeoutsMs();
        QVariantList list;
        list.reserve(static_cast<qsizetype>(names.size()));
        for (size_t i = 0; i < names.size(); ++i) {
            QVariantMap map;
            map.insert(StageKey::Name, names[i]);
            map.insert(StageKey::TimeoutMs, static_cast<int>(timeouts[i]));
            list.push_back(std::move(map));
        }
        cachedStages = std::move(list);
        cachedStagesRevision = store.stageRevision();
    }
};

IdleService::IdleService(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    connect(&d->machine, &IdleStateMachine::stagesChanged, this, &IdleService::stagesChanged);
    connect(&d->machine, &IdleStateMachine::currentStageChanged, this, &IdleService::currentStageChanged);
    connect(&d->machine, &IdleStateMachine::idled, this, &IdleService::idled);
    connect(&d->machine, &IdleStateMachine::resumed, this, &IdleService::resumed);
}

IdleService::~IdleService()
{
    d->machine.disconnect(this);
}

bool IdleService::isSupported() const
{
    // Idle detection is the core of the service; the compositor must advertise
    // ext-idle-notify-v1 (surfaced by PhosphorWayland::IdleNotifier) for the
    // service to do anything.
    return PhosphorWayland::IdleNotifier::isSupported();
}

QVariantList IdleService::stages() const
{
    if (d->cachedStagesRevision != d->store.stageRevision()) {
        d->syncStagesCache();
    }
    return d->cachedStages;
}

void IdleService::setStages(const QVariantList& stages)
{
    d->scratchStages.clear();
    d->scratchStages.reserve(static_cast<size_t>(stages.size()));
    for (const QVariant& entry : stages) {
        const QVariantMap map = entry.toMap();
        const int ms = map.value(StageKey::TimeoutMs).toInt();
        if (ms <= 0) {
            continue; // a non-positive timeout has no meaning; drop it.
        }
        d->scratchStages.push_back(IdleStageSpec{map.value(StageKey::Name).toString(), static_cast<int64_t>(ms)});
    }
    // Pass by copy via local move so a reentrant setStages() inside resumed()
    // or stagesChanged() cannot clobber the span being processed.
    const QPointer<IdleService> selfGuard(this);
    std::vector<IdleStageSpec> specs;
    specs.swap(d->scratchStages);
    d->machine.setStageSpecs(std::span<const IdleStageSpec>(specs));
    if (selfGuard && specs.capacity() > d->scratchStages.capacity()) {
        specs.clear();
        d->scratchStages.swap(specs);
    }
}

bool IdleService::isArmed() const
{
    return d->machine.isArmed();
}

int IdleService::currentStage() const
{
    return d->store.currentStage();
}

QString IdleService::currentStageName() const
{
    return d->store.currentStageName();
}

bool IdleService::isIdle() const
{
    return d->store.isIdle();
}

bool IdleService::isInhibited() const
{
    return d->store.isInhibited();
}

const IdleStore& IdleService::store() const noexcept
{
    return d->store;
}

int IdleService::inhibit()
{
    const IdleInhibitResult res = d->store.inhibit();
    if (!res.accepted) {
        return 0;
    }
    if (res.inhibitedChanged) {
        const QPointer<IdleService> selfGuard(this);
        // Inhibition pauses idle monitoring: while any cookie is held the ladder
        // is disarmed and reports active.
        d->machine.setMonitoringEnabled(false);
        if (selfGuard && d->store.isInhibited() != d->lastNotifiedInhibited) {
            d->lastNotifiedInhibited = d->store.isInhibited();
            Q_EMIT inhibitedChanged();
        }
    }
    return res.cookie;
}

bool IdleService::release(int cookie)
{
    const IdleInhibitResult res = d->store.releaseCookie(cookie);
    if (!res.accepted) {
        return false;
    }
    if (res.inhibitedChanged) {
        const QPointer<IdleService> selfGuard(this);
        d->machine.setMonitoringEnabled(true);
        if (selfGuard && d->store.isInhibited() != d->lastNotifiedInhibited) {
            d->lastNotifiedInhibited = d->store.isInhibited();
            Q_EMIT inhibitedChanged();
        }
    }
    return true;
}

} // namespace PhosphorServiceIdle
