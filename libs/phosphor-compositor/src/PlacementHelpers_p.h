// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorCompositor/HostTypes.h>

#include <QString>
#include <QStringView>

namespace PhosphorCompositor::detail {

[[nodiscard]] inline QStringView extractWindowSuffixView(QStringView id) noexcept
{
    const qsizetype pipe = id.lastIndexOf(QLatin1Char('|'));
    if (pipe >= 0 && pipe + 1 < id.size()) {
        return id.mid(pipe + 1);
    }
    return id;
}

[[nodiscard]] inline QString nonOwningString(QStringView view) noexcept
{
    return QString::fromRawData(view.constData(), view.size());
}

[[nodiscard]] inline bool matchesDesktopAndActivity(const WindowSnapshot& snap, const QString& currentDesk,
                                                    const QString& activeActivity)
{
    if (!currentDesk.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllDesktops) && !snap.desktops.isEmpty()
        && !snap.desktops.contains(currentDesk)) {
        return false;
    }
    if (!activeActivity.isEmpty() && !hasState(snap.state, WindowStateFlags::OnAllActivities)
        && !snap.activities.isEmpty() && !snap.activities.contains(activeActivity)) {
        return false;
    }
    return true;
}

} // namespace PhosphorCompositor::detail
