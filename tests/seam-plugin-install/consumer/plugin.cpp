// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A seam plugin with the metadata every seam needs. Its build adds the ABI
// stamp.

#include <QObject>

Q_DECL_IMPORT int seamConsumerCore();

class ExampleSeamPlugin : public QObject
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.example.Seam/1" FILE "metadata.json")
public:
    Q_INVOKABLE int answer() const
    {
        return seamConsumerCore();
    }
};

#include "plugin.moc"
