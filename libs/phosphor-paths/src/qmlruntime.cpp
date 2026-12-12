// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorPaths/QmlRuntime.h"

#include <QByteArray>
#include <QVersionNumber>
#include <QtGlobal>

namespace PhosphorPaths {

namespace {

/// The first Qt release that holds the fix of QTBUG-152364.
const QVersionNumber& firstFixedQt()
{
    static const QVersionNumber version(6, 12, 2);
    return version;
}

} // namespace

bool applyQmlRuntimeFixes()
{
    return applyQmlRuntimeFixes(QVersionNumber::fromString(QString::fromLatin1(qVersion())));
}

bool applyQmlRuntimeFixes(const QVersionNumber& runtime)
{
    if (runtime.isNull() || runtime >= firstFixedQt()) {
        return false;
    }
    // A value that the engine reads as a number stays. The engine reads an
    // empty value or another text as unset, and then collects incrementally.
    bool userValue = false;
    qEnvironmentVariableIntValue("QV4_GC_TIMELIMIT", &userValue);
    if (userValue) {
        return false;
    }
    return qputenv("QV4_GC_TIMELIMIT", QByteArrayLiteral("0"));
}

} // namespace PhosphorPaths
