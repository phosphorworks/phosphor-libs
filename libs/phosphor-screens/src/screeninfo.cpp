// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// QML payload shape — five changes consumers should audit:
//   1. `width` / `height` keys are emitted independently when only one
//      dimension is positive (previously: all-or-nothing).
//   2. `resolution` is only emitted when BOTH width and height are positive.
//   3. `isVirtualScreen` is ALWAYS present in every map (previously:
//      only when true).
//   4. `x` / `y` (screen-space origin) are ALWAYS present, including 0,0
//      and negative coordinates — unlike width/height they are never
//      skipped, so spatial-arrangement consumers see every monitor.
//   5. `displayLabel` is ALWAYS present — a precomputed make/model + ` (W×H)`
//      label (or `VS<n> — <monitor>` for a virtual screen) with a
//      ` · <connector>` disambiguation suffix; bind it instead of reassembling
//      the name / manufacturer / model / resolution fields.
// QML consumers relying on `Object.keys(map).includes('isVirtualScreen')`
// semantics for physical-vs-virtual disambiguation must be audited; see
// libs/phosphor-screens/CHANGES.md for full rationale.

#include "PhosphorScreens/ScreenInfo.h"
#include "screenslogging.h"

#include <charconv>

namespace PhosphorScreens {

namespace {

QString formatResolution(int width, int height)
{
    char wBuf[16];
    char hBuf[16];
    const auto [wEnd, wEc] = std::to_chars(wBuf, wBuf + sizeof(wBuf), width);
    const auto [hEnd, hEc] = std::to_chars(hBuf, hBuf + sizeof(hBuf), height);
    if (wEc != std::errc{} || hEc != std::errc{}) {
        return QStringLiteral("%1×%2").arg(width).arg(height);
    }
    const qsizetype wLen = static_cast<qsizetype>(wEnd - wBuf);
    const qsizetype hLen = static_cast<qsizetype>(hEnd - hBuf);
    QString out;
    out.reserve(wLen + 1 + hLen);
    out.append(QLatin1StringView(wBuf, wLen));
    out.append(QChar(0x00D7)); // '×'
    out.append(QLatin1StringView(hBuf, hLen));
    return out;
}

} // namespace

QVariantList screenInfoListToVariantList(const QList<ScreenInfo>& screens)
{
    static const QString kName = QStringLiteral("name");
    static const QString kIsPrimary = QStringLiteral("isPrimary");
    static const QString kManufacturer = QStringLiteral("manufacturer");
    static const QString kModel = QStringLiteral("model");
    static const QString kWidth = QStringLiteral("width");
    static const QString kHeight = QStringLiteral("height");
    static const QString kResolution = QStringLiteral("resolution");
    static const QString kX = QStringLiteral("x");
    static const QString kY = QStringLiteral("y");
    static const QString kScreenId = QStringLiteral("screenId");
    static const QString kIsVirtualScreen = QStringLiteral("isVirtualScreen");
    static const QString kVirtualIndex = QStringLiteral("virtualIndex");
    static const QString kVirtualDisplayName = QStringLiteral("virtualDisplayName");
    static const QString kConnectorName = QStringLiteral("connectorName");
    static const QString kDisplayLabel = QStringLiteral("displayLabel");
    static const QString kEmDashSep = QStringLiteral(" — ");
    static const QString kMidDotSep = QStringLiteral(" · ");

    QVariantList list;
    list.reserve(screens.size());

    for (const ScreenInfo& s : screens) {
        // Sanity-check the virtual identity payload. The producer
        // contract is virtualIndex >= 0 when isVirtualScreen is true
        // (header docstring). A negative index plus the truthy flag
        // surfaces as "VS0" via `virtualIndex + 1`, which is
        // misleading; warn so producers find the regression instead
        // of silently shipping a wrong tile label.
        if (s.isVirtualScreen && s.virtualIndex < 0) {
            qCWarning(lcPhosphorScreens) << Q_FUNC_INFO << "virtual screen with virtualIndex < 0 (=" << s.virtualIndex
                                         << ") — label will report VS" << (s.virtualIndex + 1);
        }

        const bool hasManuf = !s.manufacturer.isEmpty();
        const bool hasModel = !s.model.isEmpty();
        const bool hasVendorModel = hasManuf || hasModel;
        const bool hasResolution = s.width > 0 && s.height > 0;
        const QString resolutionStr = hasResolution ? formatResolution(s.width, s.height) : QString();

        QVariantMap map;
        map.insert(kName, s.name);
        map.insert(kIsPrimary, s.isPrimary);
        if (hasManuf) {
            map.insert(kManufacturer, s.manufacturer);
        }
        if (hasModel) {
            map.insert(kModel, s.model);
        }
        // Emit each dimension independently — the previous all-or-
        // nothing form dropped both width and height when only one
        // was positive, even though consumers binding `map.width`
        // separately can handle a sentinel zero.
        if (s.width > 0) {
            map.insert(kWidth, s.width);
        }
        if (s.height > 0) {
            map.insert(kHeight, s.height);
        }
        if (hasResolution) {
            map.insert(kResolution, resolutionStr);
        }
        // Position is always emitted (unlike width/height): 0,0 is a valid
        // screen-space origin, so the >0 skip used for dimensions would
        // wrongly drop a monitor sitting at the coordinate origin from a
        // multi-monitor map.
        map.insert(kX, s.x);
        map.insert(kY, s.y);
        if (!s.screenId.isEmpty()) {
            map.insert(kScreenId, s.screenId);
        }
        // Always emit the flag — QML consumers that test
        // `map.isVirtualScreen` would otherwise see `undefined` for
        // physical screens (a key that's absent reads as undefined,
        // not false) and have to write `=== true` instead.
        map.insert(kIsVirtualScreen, s.isVirtualScreen);
        if (s.isVirtualScreen) {
            map.insert(kVirtualIndex, s.virtualIndex);
            if (!s.virtualDisplayName.isEmpty()) {
                map.insert(kVirtualDisplayName, s.virtualDisplayName);
            }
        }
        if (!s.connectorName.isEmpty()) {
            map.insert(kConnectorName, s.connectorName);
        }

        // Pre-computed display label for QML consumers (context menus,
        // selectors, etc.). Built directly into one pre-reserved buffer to
        // avoid temporary QStringList and formatting allocations.
        const qsizetype vendorLen = s.manufacturer.size() + s.model.size() + (hasManuf && hasModel ? 1 : 0);
        const qsizetype estLen =
            (s.isVirtualScreen ? (s.virtualDisplayName.isEmpty() ? 16 : s.virtualDisplayName.size()) + 3 : 0)
            + (hasVendorModel ? vendorLen : qMax(s.name.size(), s.connectorName.size()))
            + (hasResolution ? resolutionStr.size() + 3 : 0)
            + (!s.connectorName.isEmpty() ? s.connectorName.size() + 3 : 0);
        QString label;
        label.reserve(estLen);

        auto appendVendorModel = [&]() {
            if (hasManuf) {
                label.append(s.manufacturer);
            }
            if (hasManuf && hasModel) {
                label.append(QLatin1Char(' '));
            }
            if (hasModel) {
                label.append(s.model);
            }
        };

        if (s.isVirtualScreen) {
            if (!s.virtualDisplayName.isEmpty()) {
                label.append(s.virtualDisplayName);
            } else {
                label.append(QLatin1StringView("VS"));
                char idxBuf[16];
                const auto [idxEnd, idxEc] = std::to_chars(idxBuf, idxBuf + sizeof(idxBuf), s.virtualIndex + 1);
                if (idxEc == std::errc{}) {
                    label.append(QLatin1StringView(idxBuf, static_cast<qsizetype>(idxEnd - idxBuf)));
                } else {
                    label.append(QString::number(s.virtualIndex + 1));
                }
            }
            if (hasVendorModel) {
                label.append(kEmDashSep);
                appendVendorModel();
            } else if (!s.connectorName.isEmpty()) {
                label.append(kEmDashSep);
                label.append(s.connectorName);
            }
        } else if (hasVendorModel) {
            appendVendorModel();
        } else {
            label.append(s.name);
        }

        if (hasResolution) {
            label.append(QLatin1StringView(" ("));
            label.append(resolutionStr);
            label.append(QLatin1Char(')'));
        }
        // Disambiguate monitors that share a make/model by appending the
        // physical connector — two "LG Ultra HD" panels become "… · DP-1" /
        // "… · HDMI-A-1". Skip only when the connector is already the label's
        // monitor name (no make/model).
        if (!s.connectorName.isEmpty()) {
            const bool connectorAlreadyShown = !hasVendorModel && (s.isVirtualScreen || s.name == s.connectorName);
            if (!connectorAlreadyShown) {
                label.append(kMidDotSep);
                label.append(s.connectorName);
            }
        }
        map.insert(kDisplayLabel, std::move(label));

        list.append(std::move(map));
    }

    return list;
}

} // namespace PhosphorScreens
