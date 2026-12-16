// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/TriggerParser.h>

#include <QMetaType>

namespace PhosphorCompositor {
namespace TriggerParser {

namespace {

[[nodiscard]] ParsedTrigger extractTriggerFromMap(const QVariantMap& map, const QString& modifierFieldName,
                                                  const QString& mouseButtonFieldName)
{
    ParsedTrigger pt;
    if (const auto it = map.constFind(modifierFieldName); it != map.constEnd()) {
        pt.modifier = it.value().toInt();
    }
    if (const auto it = map.constFind(mouseButtonFieldName); it != map.constEnd()) {
        pt.mouseButton = it.value().toInt();
    }
    return pt;
}

[[nodiscard]] ParsedTrigger parseTriggerElement(const QVariant& element, const QString& modifierFieldName,
                                                const QString& mouseButtonFieldName)
{
    if (element.metaType().id() == QMetaType::QVariantMap) {
        return extractTriggerFromMap(*static_cast<const QVariantMap*>(element.constData()), modifierFieldName,
                                     mouseButtonFieldName);
    }
    QVariantMap map;
    if (element.canConvert<QDBusArgument>()) {
        const QDBusArgument elemArg = element.value<QDBusArgument>();
        elemArg >> map;
    } else {
        map = element.toMap();
    }
    return extractTriggerFromMap(map, modifierFieldName, mouseButtonFieldName);
}

} // namespace

QVector<ParsedTrigger> parseTriggers(const QVariant& triggerVariant, const QString& modifierFieldName,
                                     const QString& mouseButtonFieldName)
{
    QVector<ParsedTrigger> result;
    if (triggerVariant.canConvert<QDBusArgument>()) {
        const QDBusArgument arg = triggerVariant.value<QDBusArgument>();
        arg.beginArray();
        while (!arg.atEnd()) {
            QVariant element;
            arg >> element;
            result.append(parseTriggerElement(element, modifierFieldName, mouseButtonFieldName));
        }
        arg.endArray();
        return result;
    }

    if (triggerVariant.metaType().id() == QMetaType::QVariantList) {
        const auto& triggerList = *static_cast<const QVariantList*>(triggerVariant.constData());
        result.reserve(triggerList.size());
        for (const QVariant& t : triggerList) {
            result.append(parseTriggerElement(t, modifierFieldName, mouseButtonFieldName));
        }
        return result;
    }

    const QVariantList triggerList = triggerVariant.toList();
    result.reserve(triggerList.size());
    for (const QVariant& t : triggerList) {
        result.append(parseTriggerElement(t, modifierFieldName, mouseButtonFieldName));
    }
    return result;
}

} // namespace TriggerParser
} // namespace PhosphorCompositor
