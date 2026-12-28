// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PublicApi.h"

#include <QObject>

class CppPlugin : public QObject
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.example.SeamStamp/1" FILE "metadata.json")
public:
    Q_INVOKABLE int answer() const
    {
        return publicApiAnswer();
    }
};

#include "cpp_plugin.moc"
