// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShortcuts/IBackend.h>
#include <PhosphorShortcuts/Registry.h>

#include <QKeySequence>
#include <QLoggingCategory>
#include <QString>
#include <QStringList>
#include <QtTest/QtTest>

#include <memory>

using namespace PhosphorShortcuts;

class BenchBackend final : public IBackend
{
    Q_OBJECT
public:
    using IBackend::IBackend;

    void registerShortcut(const QString&, const QKeySequence&, const QKeySequence&, const QString&, bool) override
    {
        ++registers;
    }
    void updateShortcut(const QString&, const QKeySequence&, const QKeySequence&) override
    {
        ++updates;
    }
    void unregisterShortcut(const QString&) override
    {
        ++unregisters;
    }
    void flush() override
    {
        ++flushes;
        Q_EMIT ready();
    }
    void activate(const QString& id)
    {
        Q_EMIT activated(id);
    }

    qint64 registers = 0;
    qint64 updates = 0;
    qint64 unregisters = 0;
    qint64 flushes = 0;
};

class TestShortcutsBenchmark : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<BenchBackend> m_backend;
    std::unique_ptr<Registry> m_registry;
    QStringList m_ids;
    qint64 m_callbackHits = 0;

private Q_SLOTS:
    void initTestCase()
    {
        QLoggingCategory::setFilterRules(
            QStringLiteral("phosphor.shortcuts.debug=false\n"
                           "phosphor.shortcuts.info=false"));
        m_backend = std::make_unique<BenchBackend>();
        m_registry = std::make_unique<Registry>(m_backend.get());
        for (int i = 0; i < 64; ++i) {
            const QString id = QStringLiteral("action-%1").arg(i, 2, 10, QLatin1Char('0'));
            m_ids.append(id);
            const QKeySequence seq(Qt::META | (Qt::Key_A + (i % 26)));
            m_registry->bind(
                id, seq, QStringLiteral("Action %1").arg(i),
                [this]() {
                    ++m_callbackHits;
                },
                (i % 2) == 0);
        }
        m_registry->flush();
    }

    void flush_noop_64()
    {
        const qint64 before = m_backend->flushes;
        QBENCHMARK {
            m_registry->flush();
        }
        QVERIFY(m_backend->flushes > before);
    }

    void flush_singleRebind_64()
    {
        const QString target = m_ids.at(31);
        const QKeySequence seqA(QStringLiteral("Meta+Shift+K"));
        const QKeySequence seqB(QStringLiteral("Meta+Shift+L"));
        bool toggle = false;
        const qint64 before = m_backend->updates;
        QBENCHMARK {
            toggle = !toggle;
            m_registry->rebind(target, toggle ? seqA : seqB);
            m_registry->flush();
        }
        QVERIFY(m_backend->updates > before);
    }

    void bindings_all_64()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QVector<Registry::Binding> list = m_registry->bindings(false);
            sink += list.size();
        }
        QVERIFY(sink > 0);
    }

    void bindings_persistentOnly_64()
    {
        qint64 sink = 0;
        QBENCHMARK {
            const QVector<Registry::Binding> list = m_registry->bindings(true);
            sink += list.size();
        }
        QVERIFY(sink > 0);
    }

    void shortcut_lookup_64()
    {
        const QString target = m_ids.at(42);
        qint64 sink = 0;
        QBENCHMARK {
            sink += m_registry->shortcut(target).count();
        }
        QVERIFY(sink > 0);
    }

    void isActive_lookup_64()
    {
        const QString target = m_ids.at(42);
        qint64 sink = 0;
        QBENCHMARK {
            sink += m_registry->isActive(target) ? 1 : 0;
        }
        QVERIFY(sink > 0);
    }

    void activate_dispatch_64()
    {
        const QString target = m_ids.at(19);
        const qint64 before = m_callbackHits;
        QBENCHMARK {
            m_backend->activate(target);
        }
        QVERIFY(m_callbackHits > before);
    }

    void bindUnbindTransient_64()
    {
        const QString transientId = QStringLiteral("transient-cancel");
        const QKeySequence esc(Qt::Key_Escape);
        const QString desc = QStringLiteral("Cancel");
        const qint64 before = m_backend->unregisters;
        QBENCHMARK {
            m_registry->bind(transientId, esc, desc, {}, false);
            m_registry->flush();
            m_registry->unbind(transientId);
        }
        QVERIFY(m_backend->unregisters > before);
    }
};

QTEST_MAIN(TestShortcutsBenchmark)
#include "test_shortcuts_benchmark.moc"
