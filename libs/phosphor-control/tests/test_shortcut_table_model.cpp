// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PluralForms.h"

#include <QAbstractItemModel>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ShortcutTable.h>
#include <PhosphorControl/ShortcutTableModel.h>
#include <PhosphorControl/StagingDomain.h>

using PhosphorControl::ApplicationController;
using PhosphorControl::IShortcutTableProvider;
using PhosphorControl::ShortcutTableEntry;
using PhosphorControl::ShortcutTableModel;
using PhosphorControl::ShortcutTableProviderNotifier;
using PhosphorControl::StagingDomain;

namespace {

class StagedShortcutProvider : public StagingDomain, public IShortcutTableProvider
{
    Q_OBJECT

public:
    explicit StagedShortcutProvider(QList<ShortcutTableEntry> initial, QObject* parent = nullptr)
        : StagingDomain(parent)
        , m_committed(std::move(initial))
        , m_staged(m_committed)
        , m_notifier(this)
    {
    }

    ShortcutTableProviderNotifier* notifier()
    {
        return &m_notifier;
    }

    bool isDirty() const override
    {
        return m_staged != m_committed;
    }

    void apply() override
    {
        const bool wasDirty = isDirty();
        m_committed = m_staged;
        if (wasDirty) {
            Q_EMIT dirtyChanged();
        }
        Q_EMIT applyResult(true, {});
    }

    void discard() override
    {
        const bool wasDirty = isDirty();
        m_staged = m_committed;
        if (wasDirty) {
            Q_EMIT dirtyChanged();
        }
        Q_EMIT m_notifier.entriesChanged();
        Q_EMIT discardResult(true, {});
    }

    QList<ShortcutTableEntry> shortcutTableEntries() const override
    {
        return m_staged;
    }

    bool setShortcutSequence(const QString& actionId, const QString& sequence) override
    {
        for (ShortcutTableEntry& entry : m_staged) {
            if (entry.actionId == actionId) {
                if (!entry.editable) {
                    return false;
                }
                const bool wasDirty = isDirty();
                entry.sequence = sequence;
                if (isDirty() != wasDirty) {
                    Q_EMIT dirtyChanged();
                }
                return true;
            }
        }
        return false;
    }

    bool resetShortcut(const QString& actionId) override
    {
        for (ShortcutTableEntry& entry : m_staged) {
            if (entry.actionId == actionId) {
                if (!entry.editable) {
                    return false;
                }
                const bool wasDirty = isDirty();
                entry.sequence = entry.defaultSequence;
                if (isDirty() != wasDirty) {
                    Q_EMIT dirtyChanged();
                }
                return true;
            }
        }
        return false;
    }

    void pushExternalChange(const QString& actionId, const QString& sequence)
    {
        for (ShortcutTableEntry& entry : m_staged) {
            if (entry.actionId == actionId) {
                entry.sequence = sequence;
            }
        }
        Q_EMIT m_notifier.entriesChanged();
    }

private:
    QList<ShortcutTableEntry> m_committed;
    QList<ShortcutTableEntry> m_staged;
    ShortcutTableProviderNotifier m_notifier;
};

ShortcutTableEntry makeEntry(const QString& subject, const QString& actionId, const QString& label,
                             const QString& sequence, const QString& defaultSeq = {}, bool editable = true,
                             const QString& source = {}, int order = 0, QVariantMap metadata = {})
{
    ShortcutTableEntry e;
    e.source = source;
    e.subject = subject;
    e.actionId = actionId;
    e.label = label;
    e.sequence = sequence;
    e.defaultSequence = defaultSeq.isNull() ? sequence : defaultSeq;
    e.editable = editable;
    e.order = order;
    e.metadata = std::move(metadata);
    return e;
}

} // namespace

class TestShortcutTableModel : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void normalizesStandardAndFallbackSequences()
    {
        QCOMPARE(ShortcutTableModel::normalizeSequence(QString()), QString());
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("   ")), QString());
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Alt+Meta+[")), QStringLiteral("Meta+Alt+["));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("ctrl+shift+a")), QStringLiteral("Ctrl+Shift+A"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("  Meta+Alt+P  ")), QStringLiteral("Meta+Alt+P"));
        // Modifier aliases and casing normalize through QKeySequence::PortableText.
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Super+a")), QStringLiteral("Meta+A"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Super+left")), QStringLiteral("Meta+Left"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Control+shift+a")),
                 QStringLiteral("Ctrl+Shift+A"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Win+Tab")), QStringLiteral("Meta+Tab"));
        // Comma and plus keys immediately after '+' are preserved rather than split.
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Super+,")), QStringLiteral("Meta+,"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral(",")), QStringLiteral(","));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Ctrl+K, Super+,")),
                 QStringLiteral("Ctrl+K, Meta+,"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Super++")), QStringLiteral("Meta++"));
        // Non-Qt custom tokens fall back to canonical modifier ordering.
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("alt+super+WheelUp")),
                 QStringLiteral("Meta+Alt+WheelUp"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Shift+Ctrl+WheelDown")),
                 QStringLiteral("Ctrl+Shift+WheelDown"));
        QCOMPARE(ShortcutTableModel::normalizeSequence(QStringLiteral("Super+a, alt+super+WheelUp")),
                 QStringLiteral("Meta+A, Meta+Alt+WheelUp"));
    }

    void aggregatesAcrossModulesAndDetectsCrossModuleConflicts()
    {
        ShortcutTableModel model;
        QSignalSpy countSpy(&model, &ShortcutTableModel::countChanged);
        QSignalSpy conflictSpy(&model, &ShortcutTableModel::conflictsChanged);
        QSignalSpy subjectsSpy(&model, &ShortcutTableModel::subjectsChanged);

        StagedShortcutProvider modA({
            makeEntry(QStringLiteral("Windows"), QStringLiteral("focus-left"), QStringLiteral("Focus left"),
                      QStringLiteral("Alt+Meta+["), QStringLiteral("Meta+Alt+["), true, QStringLiteral("Compositor"),
                      20),
            makeEntry(QStringLiteral("Windows"), QStringLiteral("close"), QStringLiteral("Close window"),
                      QStringLiteral("Meta+Q"), QStringLiteral("Meta+Q"), true, QStringLiteral("Compositor"), 10),
            makeEntry(QStringLiteral("Commands"), QStringLiteral("open-term"), QStringLiteral("Open terminal"),
                      QString(), QString(), true, QStringLiteral("Compositor"), 30,
                      {{QStringLiteral("command"), QStringLiteral("terminal")}}),
        });
        StagedShortcutProvider modB({
            makeEntry(QStringLiteral("Layouts"), QStringLiteral("prev-layout"), QStringLiteral("Previous layout"),
                      QStringLiteral("Meta+Alt+["), QStringLiteral("Meta+Alt+["), true, QStringLiteral("Manager"), 5),
            makeEntry(QStringLiteral("Layouts"), QStringLiteral("unassigned"), QStringLiteral("Unassigned action"),
                      QString(), QString(), true, QStringLiteral("Manager"), 10),
        });

        QVERIFY(model.registerProvider(QStringLiteral("mod-a"), &modA, modA.notifier()));
        QVERIFY(model.registerProvider(QStringLiteral("mod-b"), &modB, modB.notifier()));
        // Duplicate registration is rejected.
        QVERIFY(!model.registerProvider(QStringLiteral("mod-a"), &modA, modA.notifier()));
        QVERIFY(!model.registerProvider(QStringLiteral("mod-a"), nullptr));

        QCOMPARE(model.rowCount(), 5);
        QCOMPARE(countSpy.size(), 2);

        // Order within mod-a respects `order` (10, 20, 30), then mod-b (5, 10).
        QCOMPARE(model.data(model.index(0), ShortcutTableModel::ActionIdRole).toString(), QStringLiteral("close"));
        QCOMPARE(model.data(model.index(1), ShortcutTableModel::ActionIdRole).toString(), QStringLiteral("focus-left"));
        QCOMPARE(model.data(model.index(2), ShortcutTableModel::ActionIdRole).toString(), QStringLiteral("open-term"));
        QCOMPARE(model.data(model.index(2), ShortcutTableModel::MetadataRole).toMap().value(QStringLiteral("command")),
                 QVariant(QStringLiteral("terminal")));
        QCOMPARE(model.data(model.index(3), ShortcutTableModel::ActionIdRole).toString(),
                 QStringLiteral("prev-layout"));
        QCOMPARE(model.data(model.index(4), ShortcutTableModel::ActionIdRole).toString(), QStringLiteral("unassigned"));

        // Module id is auto-filled from registration.
        QCOMPARE(model.data(model.index(0), ShortcutTableModel::ModuleIdRole).toString(), QStringLiteral("mod-a"));
        QCOMPARE(model.data(model.index(3), ShortcutTableModel::ModuleIdRole).toString(), QStringLiteral("mod-b"));

        // Distinct subjects in display order.
        QCOMPARE(model.subjects(),
                 QStringList({QStringLiteral("Windows"), QStringLiteral("Commands"), QStringLiteral("Layouts")}));
        QVERIFY(subjectsSpy.size() >= 2);

        // Empty sequences never conflict; normalized "Alt+Meta+[" and "Meta+Alt+[" DO conflict.
        QCOMPARE(model.conflictCount(), 1);
        QVERIFY(!model.conflictSummary().isEmpty());
        QVERIFY(model.conflictSummary().contains(QStringLiteral("Meta+Alt+[")));
        QVERIFY(model.conflictSummary().contains(QStringLiteral("Focus left")));
        QVERIFY(model.conflictSummary().contains(QStringLiteral("Previous layout")));
        QCOMPARE(conflictSpy.size(), 1);

        QVERIFY(!model.data(model.index(0), ShortcutTableModel::HasConflictRole).toBool());
        QVERIFY(model.data(model.index(1), ShortcutTableModel::HasConflictRole).toBool());
        QCOMPARE(model.data(model.index(1), ShortcutTableModel::ConflictTargetsRole).toStringList(),
                 QStringList({QStringLiteral("Previous layout")}));
        QVERIFY(!model.data(model.index(2), ShortcutTableModel::HasConflictRole).toBool());
        QVERIFY(model.data(model.index(3), ShortcutTableModel::HasConflictRole).toBool());
        QCOMPARE(model.data(model.index(3), ShortcutTableModel::ConflictTargetsRole).toStringList(),
                 QStringList({QStringLiteral("Focus left")}));
        QVERIFY(!model.data(model.index(4), ShortcutTableModel::HasConflictRole).toBool());

        const QVariantMap conflict = model.conflicts().first().toMap();
        QCOMPARE(conflict.value(QStringLiteral("sequence")).toString(), QStringLiteral("Meta+Alt+["));
        QCOMPARE(conflict.value(QStringLiteral("count")).toInt(), 2);
        QCOMPARE(conflict.value(QStringLiteral("labels")).toStringList(),
                 QStringList({QStringLiteral("Focus left"), QStringLiteral("Previous layout")}));

        // entryAt matches role data; out of range returns empty.
        const QVariantMap row1 = model.entryAt(1);
        QCOMPARE(row1.value(QStringLiteral("moduleId")).toString(), QStringLiteral("mod-a"));
        QCOMPARE(row1.value(QStringLiteral("normalizedSequence")).toString(), QStringLiteral("Meta+Alt+["));
        QVERIFY(row1.value(QStringLiteral("hasConflict")).toBool());
        QVERIFY(model.entryAt(-1).isEmpty());
        QVERIFY(model.entryAt(99).isEmpty());
    }

    void routesEditsResetsAndStagingDomainDiscard()
    {
        ApplicationController app;
        ShortcutTableModel model;

        auto* provider = new StagedShortcutProvider(
            {
                makeEntry(QStringLiteral("General"), QStringLiteral("act-1"), QStringLiteral("Action 1"),
                          QStringLiteral("Meta+1"), QStringLiteral("Meta+1"), true),
                makeEntry(QStringLiteral("General"), QStringLiteral("act-2"), QStringLiteral("Action 2"),
                          QStringLiteral("Meta+2"), QStringLiteral("Meta+2"), true),
                makeEntry(QStringLiteral("General"), QStringLiteral("locked"), QStringLiteral("Locked"),
                          QStringLiteral("Meta+L"), QStringLiteral("Meta+L"), false),
            },
            &app);
        QVERIFY(app.registerDomain(provider));
        QVERIFY(model.registerProvider(QStringLiteral("mod"), provider, provider->notifier()));
        QVERIFY(!app.isDirty());
        QCOMPARE(model.conflictCount(), 0);

        // Editing a non-editable row or invalid index fails without dirtying.
        QVERIFY(!model.setSequence(-1, QStringLiteral("Meta+9")));
        QVERIFY(!model.setSequence(99, QStringLiteral("Meta+9")));
        QVERIFY(!model.setSequence(2, QStringLiteral("Meta+9")));
        QVERIFY(!model.resetShortcut(2));
        QVERIFY(!app.isDirty());

        // In-place edit uses dataChanged rather than resetting the model.
        QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
        QSignalSpy dataSpy(&model, &QAbstractItemModel::dataChanged);
        QVERIFY(model.setSequence(0, QStringLiteral("Meta+2")));
        QCOMPARE(resetSpy.size(), 0);
        QCOMPARE(dataSpy.size(), 1);
        QVERIFY(app.isDirty());
        QVERIFY(model.data(model.index(0), ShortcutTableModel::IsModifiedRole).toBool());
        QCOMPARE(model.conflictCount(), 1);

        // Reset restores default and clears conflict + dirty state.
        QVERIFY(model.resetShortcut(0));
        QVERIFY(!app.isDirty());
        QCOMPARE(model.conflictCount(), 0);
        QVERIFY(!model.data(model.index(0), ShortcutTableModel::IsModifiedRole).toBool());

        // Stage another edit, then discardAll() through ApplicationController.
        QVERIFY(model.setSequence(1, QStringLiteral("Meta+1")));
        QVERIFY(app.isDirty());
        QCOMPARE(model.conflictCount(), 1);

        app.discardAll();
        QVERIFY(!app.isDirty());
        QCOMPARE(model.conflictCount(), 0);
        QCOMPARE(model.data(model.index(1), ShortcutTableModel::SequenceRole).toString(), QStringLiteral("Meta+2"));

        // External notifier update refreshes the model.
        provider->pushExternalChange(QStringLiteral("act-1"), QStringLiteral("Ctrl+Alt+Z"));
        QCOMPARE(model.data(model.index(0), ShortcutTableModel::SequenceRole).toString(), QStringLiteral("Ctrl+Alt+Z"));
    }

    void handlesDestroyedProviderAndUnregister()
    {
        ShortcutTableModel model;
        auto* ephemeral = new StagedShortcutProvider({
            makeEntry(QStringLiteral("Temp"), QStringLiteral("tmp"), QStringLiteral("Temp Action"),
                      QStringLiteral("Meta+T")),
        });
        QVERIFY(model.registerProvider(QStringLiteral("ephemeral"), ephemeral, ephemeral->notifier()));
        QCOMPARE(model.rowCount(), 1);

        delete ephemeral;
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(model.conflictCount(), 0);

        // Unregister by moduleId removes only that module's providers.
        StagedShortcutProvider keep({
            makeEntry(QStringLiteral("Keep"), QStringLiteral("k"), QStringLiteral("Keep"), QStringLiteral("Meta+K")),
        });
        StagedShortcutProvider drop({
            makeEntry(QStringLiteral("Drop"), QStringLiteral("d"), QStringLiteral("Drop"), QStringLiteral("Meta+K")),
        });
        QVERIFY(model.registerProvider(QStringLiteral("keep"), &keep));
        QVERIFY(model.registerProvider(QStringLiteral("drop"), &drop));
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.conflictCount(), 1);

        model.unregisterModuleProviders(QStringLiteral("drop"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.conflictCount(), 0);
        QCOMPARE(model.data(model.index(0), ShortcutTableModel::ModuleIdRole).toString(), QStringLiteral("keep"));
    }

    void setModuleProvidersAutoDetectsQObjectChecksThreadAndDeduplicates()
    {
        ShortcutTableModel model;

        StagedShortcutProvider directProvider({
            makeEntry(QStringLiteral("Direct"), QStringLiteral("dir"), QStringLiteral("Direct"),
                      QStringLiteral("Meta+D")),
        });
        QVERIFY(model.registerProvider(QStringLiteral("direct"), &directProvider));

        auto* autoDetected = new StagedShortcutProvider({
            makeEntry(QStringLiteral("Auto"), QStringLiteral("auto"), QStringLiteral("Auto"), QStringLiteral("Meta+A")),
        });

        QThread otherThread;
        StagedShortcutProvider wrongThreadProvider({
            makeEntry(QStringLiteral("Other"), QStringLiteral("other"), QStringLiteral("Other"),
                      QStringLiteral("Meta+O")),
        });
        wrongThreadProvider.moveToThread(&otherThread);

        StagedShortcutProvider goodProviderWithBadNotifier({
            makeEntry(QStringLiteral("BadNotif"), QStringLiteral("bn"), QStringLiteral("BadNotif"),
                      QStringLiteral("Meta+N")),
        });
        ShortcutTableProviderNotifier wrongThreadNotifier;
        wrongThreadNotifier.moveToThread(&otherThread);

        // Leave providerObject/isProviderObject unset: setModuleProviders must
        // auto-detect QObject, reject wrong-thread objects/notifiers, and
        // deduplicate against both m_directProviders and m_moduleProviders.
        QList<ShortcutTableModel::ProviderBinding> bindings;
        bindings.append(
            ShortcutTableModel::ProviderBinding{QStringLiteral("dup-direct"), &directProvider, {}, false, nullptr});
        bindings.append(
            ShortcutTableModel::ProviderBinding{QStringLiteral("auto-mod"), autoDetected, {}, false, nullptr});
        bindings.append(
            ShortcutTableModel::ProviderBinding{QStringLiteral("dup-mod"), autoDetected, {}, false, nullptr});
        bindings.append(ShortcutTableModel::ProviderBinding{QStringLiteral("wrong-thread"),
                                                            &wrongThreadProvider,
                                                            {},
                                                            false,
                                                            nullptr});
        bindings.append(ShortcutTableModel::ProviderBinding{QStringLiteral("bad-notifier"),
                                                            &goodProviderWithBadNotifier,
                                                            {},
                                                            false,
                                                            &wrongThreadNotifier});
        model.setModuleProviders(std::move(bindings));

        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.data(model.index(0), ShortcutTableModel::ModuleIdRole).toString(), QStringLiteral("direct"));
        QCOMPARE(model.data(model.index(1), ShortcutTableModel::ModuleIdRole).toString(), QStringLiteral("auto-mod"));

        // registerProvider rejects a provider already present in m_moduleProviders.
        QVERIFY(!model.registerProvider(QStringLiteral("dup-register"), autoDetected));

        // Because autoDetected was auto-detected as a QObject, deleting it prunes its row.
        delete autoDetected;
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0), ShortcutTableModel::ModuleIdRole).toString(), QStringLiteral("direct"));
    }

    // Polish has a form for 2 to 4, and another one for 5.
    void conflictSummaryHasTheFormOfItsNumber()
    {
        const auto summary = [](int conflicts) {
            QList<ShortcutTableEntry> entries;
            for (int i = 0; i < conflicts; ++i) {
                const QString sequence = QStringLiteral("Meta+%1").arg(i);
                for (const QLatin1String side : {QLatin1String("left"), QLatin1String("right")}) {
                    entries.append(makeEntry(QStringLiteral("Windows"), side + QString::number(i), side, sequence));
                }
            }
            StagedShortcutProvider provider(entries);
            ShortcutTableModel model;
            model.registerProvider(QStringLiteral("module"), &provider, provider.notifier());
            return model.conflictSummary();
        };
        QCOMPARE(summary(2), QStringLiteral("2 shortcut conflicts: Meta+0, Meta+1."));
        const PluralForms forms("PhosphorControl::ShortcutTableModel");
        QCOMPARE(summary(3), QStringLiteral("few: 3 shortcut conflicts: Meta+0, Meta+1, Meta+2."));
        QVERIFY(summary(5).startsWith(QStringLiteral("many: 5 shortcut conflicts: Meta+0, ")));
    }
};

QTEST_MAIN(TestShortcutTableModel)
#include "test_shortcut_table_model.moc"
