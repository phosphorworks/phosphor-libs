// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorCompositor/IHost.h>
#include <PhosphorProtocol/ZoneTypes.h>

#include <QSet>
#include <QString>

#include <functional>

namespace PhosphorCompositor::SnapAssistFilter::detail {

[[nodiscard]] PhosphorProtocol::SnapAssistCandidateList
buildCandidatesImpl(const IHost* host, const QString& excludeWindowId, const QString& screenId,
                    const QSet<QString>& snappedWindowIds,
                    const std::function<bool(const WindowSnapshot&)>& windowFilter,
                    const std::function<QString(const WindowSnapshot&)>& handleResolver);

} // namespace PhosphorCompositor::SnapAssistFilter::detail
