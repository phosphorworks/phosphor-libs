// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "PhosphorControl/StagingDomain.h"

#include <QString>
#include <QStringList>

namespace PhosphorControl {

/**
 * Base class for a settings page: a staging domain backed by a QML page
 * that appears in the sidebar.
 *
 * Subclasses provide the page identity (id) and the staged-state methods
 * inherited from StagingDomain. Title and qmlSource are wired at
 * registration time by ApplicationController::registerPage().
 *
 * The id must be globally unique within the application and stable across
 * runs — it is used by PageRegistry for lookup, by ApplicationController
 * to address the current page, and by QML for state restoration.
 */
class PHOSPHORCONTROL_EXPORT PageController : public StagingDomain
{
    Q_OBJECT
    Q_PROPERTY(QString id READ id CONSTANT)

public:
    explicit PageController(QString id, QObject* parent = nullptr);
    ~PageController() override;

    QString id() const;

    /// Discards the staged edits of this page only, for
    /// ApplicationController::discardCurrentPage(). It calls discard(). A
    /// page whose discard() does nothing, because another domain reloads the
    /// page in the same discardAll(), overrides discardPage() to discard its
    /// own edits.
    virtual void discardPage();

    /// The ids of the other pages that this page stands in for, such as the
    /// hidden pages of a group that a condensed page shows. The domains
    /// attached to those pages (ApplicationController::attachDomainToPage)
    /// count toward the dirty mark, the Reset and the Discard of this page
    /// too. Empty by default. Keep the answer the same while the mode of the
    /// registry stays the same: ApplicationController reads it again after
    /// each mode change. Keep the call cheap, because each rebuild of the
    /// dirty set calls it for every page.
    virtual QStringList coveredPageIds() const;

private:
    QString m_id;
};

} // namespace PhosphorControl
