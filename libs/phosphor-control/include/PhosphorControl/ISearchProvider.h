// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "PhosphorControl/SearchEntry.h"
#include "phosphorcontrol_export.h"

#include <QObject>
#include <QVector>

namespace PhosphorControl {

/**
 * @brief Source of dynamic (content) search entries — rules, shaders,
 *        layouts, virtual screens, etc.
 *
 * Implemented by the consuming app and registered with SearchController. The
 * controller calls searchEntries() lazily while (re)building its index (after
 * an invalidate()), so implementations should cheaply snapshot their current
 * model rather than hold the controller's index live. Static page / anchor
 * entries do NOT use this — they go through SearchController directly.
 */
class ISearchProvider
{
public:
    virtual ~ISearchProvider() = default;

    /// Current searchable entries from this source (snapshot).
    virtual QVector<SearchEntry> searchEntries() const = 0;
};

/// Says that the entries of a search provider changed, so whoever lists them
/// asks the provider again. A control module hands one, with its provider, to
/// ModuleContext::registerSearchProvider, and emits entriesChanged() when the
/// content its provider lists changes (a rule is added, a layout renamed).
/// ModuleHost then has its SearchController rebuild the index, and a search
/// that stands shows the new entries. Without one, the entries are read again
/// only when something else rebuilds the index. The module owns the notifier,
/// and it lives as long as the provider does.
class PHOSPHORCONTROL_EXPORT SearchProviderNotifier : public QObject
{
    Q_OBJECT

public:
    explicit SearchProviderNotifier(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

Q_SIGNALS:
    /// The provider's entries changed.
    void entriesChanged();
};

} // namespace PhosphorControl
