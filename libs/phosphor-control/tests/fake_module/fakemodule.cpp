// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The source of the test control modules, all but notamodule.cpp's.
// tests/CMakeLists.txt builds it once per variant, each with its own
// fake_module_config.h, which sets FAKE_MODE, and its own metadata, which
// phosphor_add_control_module_metadata turns into the module_metadata.json the
// plugin embeds, translated from the variant's TS_FILES when it has any.
// "Pages" below means context.metadata().pages, which is parents-first, not
// declaration order.
//   0  register every page and extension, and one headless domain
//   1  skip the last page
//   2  also register a page the metadata does not declare
//   3  register the first page with a controller whose id is wrong
//   4  every domain emits applyResult twice per apply()
//   5  register the first page twice
//   6  register the first page with no controller
//   7  register the headless domain twice
//   8  also register a null domain
//   9  every domain emits discardResult twice per discard()
//  10  every domain deletes itself (deleteLater) in apply()
//  12  copy the load record's content, read inside registerInto, into the
//      application property moduleLoadRecord. The record's path comes from
//      the MODULE_TEST_LOAD_RECORD environment variable.
//  13  every domain emits a second applyResult from the event loop
//  14  every domain reports a failed apply()
//  16  register the first page with no QML source
//  17  every page and every domain, the headless one and each extension's,
//      is dirty from the start
//  18  every domain sends no applyResult at all
//  19  the first page points at a QML file the module does not contain
//  20  every domain sends its one applyResult from a timer, well after apply()
//  21  the first page has a relative QML source
//  22  skip the last extension
//  23  also register an extension the metadata does not declare, and the
//      first extension a second time
//  24  register the first extension with no domain
//  25  register the first extension with the headless domain
//  26  the first extension has a relative QML source
//  27  the first extension points at a QML file the module does not contain
//  28  register the first extension with a domain that lives in another
//      thread
//  29  the headless domain's first isDirty() deletes the first extension's
//      domain and the first page's controller, as module code running while
//      the host registers what passed its checks
//  30  also open the config file $FAKE_CONFIG_PATH and register a domain
//      that writes ["Fake"][<module id>] = "applied" there on apply(), and
//      reports a commit that failed as a failed apply()
//  31  open a config file by a relative path
//  32  register the first page with a controller that lives in another
//      thread
//  33  register the first page's controller as a headless domain before it
//      is registered as the page's
//  34  also register a headless domain that lives in another thread
//  35  the first extension has no QML source
//  36  delete the first page's controller once it is registered
//  37  also register a headless domain and delete it
//  38  register the first page with the object in the application property
//      fakeForeignController as its controller
//  39  also register the object in the application property
//      fakeForeignDomain as a headless domain, when the property holds one
//  40  like 30, with a factory that makes no backend
//  41  like 30, with an empty factory
//  42  like 30, with a factory that opens the same file through the context
//      itself before it returns a backend of its own. The backend that
//      nested call returned goes into the application property
//      fakeConfigNestedBackend, the one the outer call returned into
//      fakeConfigOuterBackend, and the domain writes through the nested one.
//  43  like 30, and also register a null domain
//  44  call a function no library defines, so the library cannot be loaded.
//      tests/CMakeLists.txt links this mode so that the call survives into
//      the library.
//  45  also register a search provider with an entity entry and a setting
//      entry on the first page, at its first anchor
//  46  also register a search provider with an entity entry on a page that
//      is not the module's, and the setting entry of 45
//  47  like 45, and also register a null domain
//      The providers of 45 to 49 and of 53 are made once, by the first
//      registerInto, as ModuleContext::registerSearchProvider asks. 51 makes
//      its two on every registerInto: the host refuses both, one is deleted
//      at once, and the other, in another thread, is left until the process
//      ends.
//  48  also register a search provider with a setting entry on the first
//      page at an anchor it does not list ("nope"), a section entry and a
//      setting entry on the first extension's target page, at "speed" and at
//      "gone", section entries on that page at the first extension's own
//      anchor (`<module>:<extension>`) and at one of no extension of the
//      module (`<module>:missing`), an action entry with no page, and an
//      entity entry on the first page with no anchor
//  49  also register a null search provider, and one search provider twice
//  50  every domain reports a failed discard() and deletes itself
//      (deleteLater) in it, and the headless domain has no objectName
//  51  also register a search provider that is a QObject living in another
//      thread, and one that is a QObject it deletes once registered
//  52  deleteLater() the first page's controller and the first extension's
//      domain once registered, and the headless domain's apply() deletes the
//      last extension's domain
//  53  also register a search provider that is a QObject, with the entity
//      entry of 45, and put it in the application property
//      fakeProviderObject, so a test can delete it
//  54  also register two more headless domains: the first headless domain's
//      first isDirty() deletes the first of them, as module code running
//      while the host registers what passed its checks, and the second is
//      deleted with deleteLater() once registered
//  55  first remove the file the environment variable FAKE_REMOVE_FILE
//      names, the module's own, and run a nested event loop for a second,
//      which lets the catalog's rescan in while registerInto runs. Then
//      register like 0, or nothing at all when the environment variable
//      FAKE_REMOVE_FAIL is set, which fails the load.
//  56  delete the root object with deleteLater() and register nothing
//  57  the composition calls, on metadata with the pages general, a group
//      "group", and missing (see tests/CMakeLists.txt). Omit missing, and so
//      register neither it nor its descendants. Attach the headless domain to
//      general, and register a search provider with a notifier. Put
//      context.application() into the application property fakeApplication,
//      context.moduleIds() into fakeModuleIds, and the notifier into
//      fakeNotifier. The provider lists an entity entry
//      on general and one on missing. The application property
//      fakeDynamicTitle gives the title of the first ("Dynamic entity" when
//      it is not set). The provider also lists one on the group when the
//      application property fakeEntryOnGroup is true.
//  58  like 57, and also register the group page
//  59  like 57, and also attach the headless domain to the group page
//  60  like 57, and also attach the headless domain to missing
//  61  like 57, and also attach a domain it did not register to general
//  62  like 57, and also register missing
//  63  like 57, and also omit a page the metadata does not declare
//  64  like 57, and also omit general once the domain is attached to it
//  65  like 57, and also set a page toggle on the group page, register a
//      notice, set an unsaved changes message and set a sidebar header
//      (qrc:/fake/Page.qml) with an object. It puts them into the application
//      properties fakeToggle, fakeNotice, fakeMessage and fakeHeaderObject.
//  66  like 65, and also set a page toggle on a page the metadata does not
//      declare
//  67  like 65, and also set a page toggle on missing/child, which is under
//      the omitted page missing
//  68  like 65, with a relative sidebar header URL
//  69  like 65, and also set a second page toggle on the group page
//  70  like 65, with a sidebar header URL that names no file
//  71  like 65, and the headless domain's first isDirty() deletes the object
//      of the sidebar header, as module code running while the host registers
//      what passed its checks
//  72  register every page like 0, but omit the page missing and do not
//      register it
//  73  implements IControlModulePrepare: records "prepare:<id>" in
//      fakeOrder, registers a header control (with object), runtime page
//      aliases, static + dynamic shortcut references, a notice, and optional
//      release notes from FAKE_RELEASE_NOTES_PATH. registerInto records
//      "register:<id>" in fakeOrder and registers pages like 0
//  74  records "register:<id>" in fakeOrder and registers pages like 0
//  75  implements IControlModulePrepare: registers host items in prepare()
//      then calls context.reportError("prepare boom")
//  76  implements IControlModulePrepare: registers a relative header control
//      URL in prepare()
//  77  registers a header control (null object), runtime page/anchor aliases,
//      a static shortcut entry and a QObject shortcut provider in registerInto
//  78  registers release notes from FAKE_RELEASE_NOTES_PATH in registerInto
//  79  registers a header control with a missing QML file in registerInto
//  80  registers a staged shortcut table provider and config file in registerInto
//  81  implements IControlModulePrepare and registers a shortcut table provider
//      and config file in prepare(), updating its error on load when configured
//
// Every mode but 58 registers no group page.
//
// The first search provider asked for its entries, of any mode, copies the
// load record's content at that moment into the application property
// moduleSearchLoadRecord, when the MODULE_TEST_LOAD_RECORD environment variable
// names the record. Every search provider adds one to the application property
// fakeProvidersAsked each time it is asked.
//
// The config modes (30 and 40 to 43) record every call of their factory: the
// file it was asked to open is appended to the application property
// fakeConfigFactoryPaths. Each backend they make adds one to the application
// property fakeConfigBackendsDestroyed when it is destroyed.
//
// Every page and domain has an invokable setDirty(bool), so a test can stage
// an edit without knowing these classes. A domain's resetToDefaults() clears
// it (a page's does nothing), so a test can see a page reset reach an
// extension's section. Every page and section shows qrc:/fake/Page.qml, which
// fake.qrc compiles into the module.

#include "fake_module_config.h"

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ConfigFileEntry.h>
#include <PhosphorControl/ModuleContext.h>
#include <PhosphorControl/ControlModule.h>
#include <PhosphorControl/ISearchProvider.h>
#include <PhosphorControl/Notice.h>
#include <PhosphorControl/PageController.h>
#include <PhosphorControl/PageToggle.h>
#include <PhosphorControl/ShortcutReference.h>
#include <PhosphorControl/ShortcutTable.h>
#include <PhosphorControl/StagingDomain.h>

#include <PhosphorConfig/IBackend.h>
#include <PhosphorConfig/JsonBackend.h>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include <memory>
#include <utility>

static_assert((FAKE_MODE >= 0 && FAKE_MODE <= 10) || (FAKE_MODE >= 12 && FAKE_MODE <= 14)
                  || (FAKE_MODE >= 16 && FAKE_MODE <= 81),
              "FAKE_MODE must be one of the modes listed above");

#if FAKE_MODE == 44
// Defined by no library. The variant is built with -fplt and links with
// -z undefs and -z lazy, so the reference survives into the module as a lazily
// bound call and only an eager bind at load time reports it.
extern "C" Q_DECL_IMPORT int phosphor_control_test_missing_function();
#endif

namespace {

// A thread that is never started, for an object that has to live in another
// thread than the one registering it. Only the affinity matters, and such an
// object is never deleted, since the check it is made for refuses it.
QThread* otherThread()
{
    static QThread thread;
    return &thread;
}

void emitApply(PhosphorControl::StagingDomain* domain)
{
    if (FAKE_MODE == 18) {
        return;
    }
    if (FAKE_MODE == 20) {
        QTimer::singleShot(200, domain, [domain]() {
            Q_EMIT domain->applyResult(true, QString());
        });
        return;
    }
    if (FAKE_MODE == 14) {
        Q_EMIT domain->applyResult(false, QStringLiteral("disk full"));
        return;
    }
    Q_EMIT domain->applyResult(true, QString());
    if (FAKE_MODE == 4) {
        Q_EMIT domain->applyResult(true, QString());
    }
    if (FAKE_MODE == 13) {
        QTimer::singleShot(0, domain, [domain]() {
            Q_EMIT domain->applyResult(true, QString());
        });
    }
    if (FAKE_MODE == 10) {
        domain->deleteLater();
    }
}

void emitDiscard(PhosphorControl::StagingDomain* domain)
{
    if (FAKE_MODE == 50) {
        Q_EMIT domain->discardResult(false, QStringLiteral("locked"));
        domain->deleteLater();
        return;
    }
    Q_EMIT domain->discardResult(true, QString());
    if (FAKE_MODE == 9) {
        Q_EMIT domain->discardResult(true, QString());
    }
}

class FakePage : public PhosphorControl::PageController
{
    Q_OBJECT
public:
    FakePage(const QString& id, QObject* parent)
        : PageController(id, parent)
        , m_dirty(FAKE_MODE == 17)
    {
    }
    bool isDirty() const override
    {
        return m_dirty;
    }
    Q_INVOKABLE void setDirty(bool dirty)
    {
        if (m_dirty != dirty) {
            m_dirty = dirty;
            Q_EMIT dirtyChanged();
        }
    }
    void apply() override
    {
        setDirty(false);
        emitApply(this);
    }
    void discard() override
    {
        setDirty(false);
        emitDiscard(this);
    }

private:
    bool m_dirty;
};

class FakeDomain : public PhosphorControl::StagingDomain
{
    Q_OBJECT
public:
    explicit FakeDomain(QObject* parent)
        : StagingDomain(parent)
        , m_dirty(FAKE_MODE == 17)
    {
    }
    bool isDirty() const override
    {
        if (FAKE_MODE == 29 || FAKE_MODE == 54 || FAKE_MODE == 71) {
            deleteVictims();
        }
        return m_dirty;
    }
    /// Delete @p victim on this domain's first isDirty() in modes 29, 54 and 71,
    /// and on its first apply() in mode 52.
    void addVictim(QObject* victim)
    {
        m_victims.append(victim);
    }
    Q_INVOKABLE void setDirty(bool dirty)
    {
        if (m_dirty != dirty) {
            m_dirty = dirty;
            Q_EMIT dirtyChanged();
        }
    }
    void apply() override
    {
        if (FAKE_MODE == 52) {
            deleteVictims();
        }
        setDirty(false);
        emitApply(this);
    }
    void discard() override
    {
        setDirty(false);
        emitDiscard(this);
    }
    void resetToDefaults() override
    {
        setDirty(false);
    }

private:
    // Once, and only what it was handed.
    void deleteVictims() const
    {
        for (const QPointer<QObject>& victim : std::exchange(m_victims, {})) {
            delete victim.data();
        }
    }

    bool m_dirty = false;
    mutable QList<QPointer<QObject>> m_victims;
};

// Writes its module's key into a shared config file on apply().
class ConfigDomain : public FakeDomain
{
public:
    ConfigDomain(PhosphorConfig::IBackend* backend, QString key, QObject* parent)
        : FakeDomain(parent)
        , m_backend(backend)
        , m_key(std::move(key))
    {
    }
    void apply() override
    {
        m_backend->group(QStringLiteral("Fake"))->writeString(m_key, QStringLiteral("applied"));
        if (!m_backend->commit()) {
            // Nothing was saved, so the edit stays staged.
            Q_EMIT applyResult(false, QStringLiteral("the config file could not be written"));
            return;
        }
        FakeDomain::apply();
    }

private:
    PhosphorConfig::IBackend* m_backend;
    QString m_key;
};

// What the load record holds the first time a provider is asked for its
// entries, copied into moduleSearchLoadRecord (see the mode list).
void recordSearchLoadRecord()
{
    const QString path = qEnvironmentVariable("MODULE_TEST_LOAD_RECORD");
    if (path.isEmpty() || qApp->property("moduleSearchLoadRecord").isValid()) {
        return;
    }
    QFile record(path);
    const QByteArray content = record.open(QIODevice::ReadOnly) ? record.readAll() : QByteArray();
    qApp->setProperty("moduleSearchLoadRecord", QString::fromUtf8(content));
}

class FakeProvider : public PhosphorControl::ISearchProvider
{
public:
    explicit FakeProvider(QVector<PhosphorControl::SearchEntry> entries)
        : m_entries(std::move(entries))
    {
    }
    QVector<PhosphorControl::SearchEntry> searchEntries() const override
    {
        recordSearchLoadRecord();
        qApp->setProperty("fakeProvidersAsked", qApp->property("fakeProvidersAsked").toInt() + 1);
        return m_entries;
    }

private:
    QVector<PhosphorControl::SearchEntry> m_entries;
};

// The provider of the composition modes (57 to 71), which reads what it lists
// each time it is asked, so a test can change it and say so through the
// notifier.
class DynamicProvider : public PhosphorControl::ISearchProvider
{
public:
    DynamicProvider(QString general, QString missing, QString group)
        : m_general(std::move(general))
        , m_missing(std::move(missing))
        , m_group(std::move(group))
    {
    }
    QVector<PhosphorControl::SearchEntry> searchEntries() const override
    {
        using PhosphorControl::SearchEntry;
        const QVariant title = qApp->property("fakeDynamicTitle");
        SearchEntry dynamic;
        dynamic.kind = SearchEntry::Kind::Entity;
        dynamic.pageId = m_general;
        dynamic.title = title.isValid() ? title.toString() : QStringLiteral("Dynamic entity");
        SearchEntry omitted;
        omitted.kind = SearchEntry::Kind::Entity;
        omitted.pageId = m_missing;
        omitted.title = QStringLiteral("Omitted entity");
        QVector<SearchEntry> entries{dynamic, omitted};
        if (qApp->property("fakeEntryOnGroup").toBool()) {
            SearchEntry onGroup;
            onGroup.kind = SearchEntry::Kind::Entity;
            onGroup.pageId = m_group;
            onGroup.title = QStringLiteral("Group entity");
            entries.append(onGroup);
        }
        return entries;
    }

private:
    QString m_general;
    QString m_missing;
    QString m_group;
};

// A provider that is a QObject too, for the checks ModuleContext and the host
// make on one.
class ObjectProvider : public QObject, public FakeProvider
{
    Q_OBJECT
public:
    ObjectProvider(QVector<PhosphorControl::SearchEntry> entries, QObject* parent)
        : QObject(parent)
        , FakeProvider(std::move(entries))
    {
    }
};

class FakeShortcutProvider : public QObject, public PhosphorControl::IShortcutReferenceProvider
{
    Q_OBJECT
public:
    FakeShortcutProvider(QString propName, QString action, int order, QObject* parent)
        : QObject(parent)
        , m_propName(std::move(propName))
        , m_action(std::move(action))
        , m_order(order)
    {
    }

    QList<PhosphorControl::ShortcutReferenceEntry> shortcutReferences() const override
    {
        const QString key = qApp->property(m_propName.toUtf8().constData()).toString();
        return {PhosphorControl::ShortcutReferenceEntry{QString(), key, m_action, m_order}};
    }

private:
    QString m_propName;
    QString m_action;
    int m_order = 0;
};

class FakeShortcutTableDomain : public PhosphorControl::StagingDomain, public PhosphorControl::IShortcutTableProvider
{
    Q_OBJECT
public:
    FakeShortcutTableDomain(QString moduleId, QString initialSeq, QObject* parent)
        : StagingDomain(parent)
        , m_moduleId(std::move(moduleId))
        , m_committedSeq(initialSeq)
        , m_stagedSeq(std::move(initialSeq))
        , m_defaultSeq(QStringLiteral("Meta+Alt+1"))
        , m_notifier(this)
    {
    }

    PhosphorControl::ShortcutTableProviderNotifier* notifier()
    {
        return &m_notifier;
    }

    bool isDirty() const override
    {
        return m_stagedSeq != m_committedSeq;
    }

    void apply() override
    {
        const bool wasDirty = isDirty();
        m_committedSeq = m_stagedSeq;
        if (wasDirty) {
            Q_EMIT dirtyChanged();
        }
        Q_EMIT applyResult(true, QString());
    }

    void discard() override
    {
        const bool wasDirty = isDirty();
        m_stagedSeq = m_committedSeq;
        if (wasDirty) {
            Q_EMIT dirtyChanged();
        }
        Q_EMIT m_notifier.entriesChanged();
        Q_EMIT discardResult(true, QString());
    }

    QList<PhosphorControl::ShortcutTableEntry> shortcutTableEntries() const override
    {
        PhosphorControl::ShortcutTableEntry entry;
        entry.source = m_moduleId;
        entry.subject = QStringLiteral("Navigation");
        entry.actionId = QStringLiteral("jump-") + m_moduleId;
        entry.label = QStringLiteral("Jump ") + m_moduleId;
        entry.sequence = m_stagedSeq;
        entry.defaultSequence = m_defaultSeq;
        entry.editable = true;
        entry.order = 10;
        return {entry};
    }

    bool setShortcutSequence(const QString& actionId, const QString& sequence) override
    {
        if (actionId != QStringLiteral("jump-") + m_moduleId) {
            return false;
        }
        const bool wasDirty = isDirty();
        m_stagedSeq = sequence;
        if (isDirty() != wasDirty) {
            Q_EMIT dirtyChanged();
        }
        return true;
    }

    bool resetShortcut(const QString& actionId) override
    {
        return setShortcutSequence(actionId, m_defaultSeq);
    }

private:
    QString m_moduleId;
    QString m_committedSeq;
    QString m_stagedSeq;
    QString m_defaultSeq;
    PhosphorControl::ShortcutTableProviderNotifier m_notifier;
};

void recordOrder(const QString& entry)
{
    QStringList order = qApp->property("fakeOrder").toStringList();
    order.append(entry);
    qApp->setProperty("fakeOrder", order);
}

// The backend the config modes make, which counts its destructions in the
// application property fakeConfigBackendsDestroyed, so a test sees when the
// host or the ApplicationController lets go of one.
class CountedBackend : public PhosphorConfig::JsonBackend
{
public:
    using JsonBackend::JsonBackend;
    ~CountedBackend() override
    {
        if (qApp) {
            qApp->setProperty("fakeConfigBackendsDestroyed", qApp->property("fakeConfigBackendsDestroyed").toInt() + 1);
        }
    }
};

// The factory the config modes hand to ModuleContext::configBackend. It
// appends the file it was asked to open to the application property
// fakeConfigFactoryPaths, so a test can count the calls and read their
// argument.
std::unique_ptr<PhosphorConfig::IBackend> makeConfigBackend(const QString& file)
{
    QStringList files = qApp->property("fakeConfigFactoryPaths").toStringList();
    files.append(file);
    qApp->setProperty("fakeConfigFactoryPaths", files);
    if (FAKE_MODE == 40) {
        return nullptr;
    }
    return std::make_unique<CountedBackend>(file);
}

} // namespace

#if FAKE_MODE == 73 || FAKE_MODE == 75 || FAKE_MODE == 76 || FAKE_MODE == 81
class FakeControlModule : public QObject,
                          public PhosphorControl::IControlModule,
                          public PhosphorControl::IControlModulePrepare
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID PhosphorControlModule_iid FILE "module_metadata.json")
    Q_INTERFACES(PhosphorControl::IControlModule PhosphorControl::IControlModulePrepare)

public:
    void prepare(PhosphorControl::ModulePrepareContext& context) override
    {
        if (FAKE_MODE == 81) {
            const QString seqProp = QStringLiteral("fakeShortcutSeq_") + context.moduleId();
            const QString seq = qApp->property(seqProp.toUtf8().constData()).toString();
            if (!m_shortcutTableDomain) {
                m_shortcutTableDomain = new FakeShortcutTableDomain(
                    context.moduleId(), seq.isEmpty() ? QStringLiteral("Meta+Alt+1") : seq, this);
            }
            context.registerShortcutTableProvider(m_shortcutTableDomain.data(), m_shortcutTableDomain->notifier());
            PhosphorControl::ConfigFileEntry cfg;
            cfg.filePath = QStringLiteral("/tmp/prepared-%1.json").arg(context.moduleId());
            cfg.canOpen = true;
            context.registerConfigFile(cfg);
            return;
        }
        recordOrder(QStringLiteral("prepare:") + context.moduleId());
        if (FAKE_MODE == 76) {
            context.registerHeaderControl(QUrl(QStringLiteral("Header.qml")), nullptr, 0);
            return;
        }
        auto* const headerObj = new QObject(this);
        headerObj->setObjectName(QStringLiteral("header-") + context.moduleId());
        const QByteArray prop = QStringLiteral("fakeHeaderControl_%1").arg(context.moduleId()).toUtf8();
        qApp->setProperty(prop.constData(), QVariant::fromValue<QObject*>(headerObj));
        const int order =
            qApp->property(QStringLiteral("fakeHeaderOrder_%1").arg(context.moduleId()).toUtf8().constData()).toInt();
        context.registerHeaderControl(QUrl(QStringLiteral("qrc:/fake/Page.qml")), headerObj, order);
        context.registerPageAlias(QStringLiteral("rt-") + context.moduleId(),
                                  context.pageId(QStringLiteral("general")));
        context.registerPageAlias(QStringLiteral("shared-rt"), context.pageId(QStringLiteral("general")));
        context.registerShortcutReference(PhosphorControl::ShortcutReferenceEntry{
            QString(), QStringLiteral("Meta+1"), QStringLiteral("Static action %1").arg(context.moduleId()), 10});
        if (!m_shortcutProvider) {
            m_shortcutProvider =
                new FakeShortcutProvider(QStringLiteral("fakeShortcutKey_") + context.moduleId(),
                                         QStringLiteral("Dynamic action %1").arg(context.moduleId()), 5, this);
        }
        context.registerShortcutReferenceProvider(m_shortcutProvider.data());
        auto* const notice = new PhosphorControl::Notice(this);
        notice->setText(QStringLiteral("Prepared %1").arg(context.moduleId()));
        context.registerNotice(notice);
        const QString notesPath = qEnvironmentVariable("FAKE_RELEASE_NOTES_PATH");
        if (!notesPath.isEmpty()) {
            PhosphorControl::ReleaseNotesSource notes;
            notes.releaseFilePath = notesPath;
            notes.stateFilePath = qEnvironmentVariable("FAKE_RELEASE_STATE_PATH");
            notes.appVersion = qEnvironmentVariable("FAKE_RELEASE_VERSION");
            notes.issuesUrl = qEnvironmentVariable("FAKE_RELEASE_ISSUES_URL");
            context.registerReleaseNotes(notes);
        }
        if (FAKE_MODE == 75) {
            context.reportError(QStringLiteral("prepare boom"));
        }
    }
#else
class FakeControlModule : public QObject, public PhosphorControl::IControlModule
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID PhosphorControlModule_iid FILE "module_metadata.json")
    Q_INTERFACES(PhosphorControl::IControlModule)

public:
#endif
    void registerInto(PhosphorControl::ModuleContext& context) override
    {
        if (FAKE_MODE == 73 || FAKE_MODE == 74) {
            recordOrder(QStringLiteral("register:") + context.moduleId());
        }
#if FAKE_MODE == 44
        // Never reached: the library this call is in does not load.
        if (phosphor_control_test_missing_function() != 0) {
            return;
        }
#endif
        if (FAKE_MODE == 56) {
            deleteLater();
            return;
        }
        if (FAKE_MODE == 55) {
            QFile::remove(qEnvironmentVariable("FAKE_REMOVE_FILE"));
            QEventLoop loop;
            QTimer::singleShot(1000, &loop, &QEventLoop::quit);
            loop.exec();
            if (!qEnvironmentVariableIsEmpty("FAKE_REMOVE_FAIL")) {
                return;
            }
        }
        if (FAKE_MODE == 12) {
            QFile record(qEnvironmentVariable("MODULE_TEST_LOAD_RECORD"));
            const QByteArray content = record.open(QIODevice::ReadOnly) ? record.readAll() : QByteArray();
            qApp->setProperty("moduleLoadRecord", QString::fromUtf8(content));
        }
        const auto& pages = context.metadata().pages;
        const bool composing = FAKE_MODE >= 57 && FAKE_MODE <= 71;
        // The pages a composition mode omits, with their local descendants,
        // which come after their parent in the metadata's order.
        QSet<QString> omitted;
        if (composing || FAKE_MODE == 72) {
            context.omitPage(QStringLiteral("missing"));
            if (FAKE_MODE == 63) {
                context.omitPage(QStringLiteral("nowhere"));
            }
            for (const PhosphorControl::ModulePageMetadata& page : pages) {
                if (page.id == QLatin1String("missing") || omitted.contains(page.parent)) {
                    omitted.insert(page.id);
                }
            }
        }
        QObject* firstPage = nullptr;
        for (qsizetype i = 0; i < pages.size(); ++i) {
            if (FAKE_MODE == 1 && i == pages.size() - 1) {
                continue;
            }
            if (pages.at(i).group && FAKE_MODE != 58) {
                continue;
            }
            if (omitted.contains(pages.at(i).id) && !(FAKE_MODE == 62 && pages.at(i).id == QLatin1String("missing"))) {
                continue;
            }
            const QString local = pages.at(i).id;
            const QString id = (FAKE_MODE == 3 && i == 0) ? QStringLiteral("wrong:id") : context.pageId(local);
            QUrl source(QStringLiteral("qrc:/fake/Page.qml"));
            if (i == 0 && FAKE_MODE == 16) {
                source = QUrl();
            } else if (i == 0 && FAKE_MODE == 19) {
                source = QUrl(QStringLiteral("qrc:/fake/Missing.qml"));
            } else if (i == 0 && FAKE_MODE == 21) {
                source = QUrl(QStringLiteral("Page.qml"));
            }
            if (FAKE_MODE == 6 && i == 0) {
                context.registerPage(local, nullptr, source);
                continue;
            }
            if (FAKE_MODE == 32 && i == 0) {
                auto* const foreign = new FakePage(id, nullptr);
                foreign->moveToThread(otherThread());
                context.registerPage(local, foreign, source);
                continue;
            }
            if (FAKE_MODE == 38 && i == 0) {
                // A controller the registry already holds: the test hands
                // over this page's own placeholder, whose id matches.
                QObject* const foreign = qApp->property("fakeForeignController").value<QObject*>();
                context.registerPage(local, qobject_cast<PhosphorControl::PageController*>(foreign), source);
                continue;
            }
            auto* const page = new FakePage(id, this);
            if (FAKE_MODE == 33 && i == 0) {
                context.registerDomain(page);
            }
            context.registerPage(local, page, source);
            if (FAKE_MODE == 36 && i == 0) {
                delete page;
                continue;
            }
            if (FAKE_MODE == 29 && i == 0) {
                firstPage = page;
            }
            if (FAKE_MODE == 52 && i == 0) {
                page->deleteLater();
            }
            if (FAKE_MODE == 5 && i == 0) {
                context.registerPage(local, new FakePage(id, this), source);
            }
        }
        if (FAKE_MODE == 2) {
            context.registerPage(QStringLiteral("undeclared"),
                                 new FakePage(context.pageId(QStringLiteral("undeclared")), this),
                                 QUrl(QStringLiteral("qrc:/fake/Page.qml")));
        }
        auto* const domain = new FakeDomain(this);
        if (FAKE_MODE != 50) {
            domain->setObjectName(QStringLiteral("FakeDomain"));
        }
        if (firstPage) {
            domain->addVictim(firstPage);
        }
        context.registerDomain(domain);
        if (FAKE_MODE == 7) {
            context.registerDomain(domain);
        }
        if (FAKE_MODE == 8) {
            context.registerDomain(nullptr);
        }
        if (FAKE_MODE == 34) {
            auto* const foreign = new FakeDomain(nullptr);
            foreign->moveToThread(otherThread());
            context.registerDomain(foreign);
        }
        if (FAKE_MODE == 37) {
            auto* const doomed = new FakeDomain(this);
            context.registerDomain(doomed);
            delete doomed;
        }
        if (FAKE_MODE == 39) {
            // A domain the application tracks already, when the test handed
            // one over. Without one the module registers like mode 0.
            QObject* const foreign = qApp->property("fakeForeignDomain").value<QObject*>();
            if (auto* const tracked = qobject_cast<PhosphorControl::StagingDomain*>(foreign)) {
                context.registerDomain(tracked);
            }
        }
        if (composing) {
            context.attachDomainToPage(domain, QStringLiteral("general"));
            if (FAKE_MODE == 59) {
                context.attachDomainToPage(domain, QStringLiteral("group"));
            }
            if (FAKE_MODE == 60) {
                context.attachDomainToPage(domain, QStringLiteral("missing"));
            }
            if (FAKE_MODE == 61) {
                context.attachDomainToPage(new FakeDomain(this), QStringLiteral("general"));
            }
            if (FAKE_MODE == 64) {
                context.omitPage(QStringLiteral("general"));
            }
            if (!m_dynamicProvider) {
                m_dynamicProvider = std::make_unique<DynamicProvider>(context.pageId(QStringLiteral("general")),
                                                                      context.pageId(QStringLiteral("missing")),
                                                                      context.pageId(QStringLiteral("group")));
                m_notifier = new PhosphorControl::SearchProviderNotifier(this);
            }
            context.registerSearchProvider(m_dynamicProvider.get(), m_notifier.data());
            qApp->setProperty("fakeNotifier", QVariant::fromValue<QObject*>(m_notifier.data()));
            qApp->setProperty("fakeApplication", QVariant::fromValue<QObject*>(context.application()));
            qApp->setProperty("fakeModuleIds", context.moduleIds());
        }
        if (FAKE_MODE >= 65 && FAKE_MODE <= 71) {
            auto* const toggle = new PhosphorControl::PageToggle(this);
            auto* const notice = new PhosphorControl::Notice(this);
            auto* const message = new PhosphorControl::Notice(this);
            auto* const headerObject = new QObject(this);
            context.setPageToggle(QStringLiteral("group"), toggle);
            context.registerNotice(notice);
            context.setUnsavedChangesMessage(message);
            QUrl header(QStringLiteral("qrc:/fake/Page.qml"));
            if (FAKE_MODE == 68) {
                header = QUrl(QStringLiteral("Header.qml"));
            } else if (FAKE_MODE == 70) {
                header = QUrl(QStringLiteral("qrc:/fake/MissingHeader.qml"));
            }
            context.setSidebarHeader(header, headerObject);
            if (FAKE_MODE == 71) {
                domain->addVictim(headerObject);
            }
            if (FAKE_MODE == 66) {
                context.setPageToggle(QStringLiteral("nowhere"), new PhosphorControl::PageToggle(this));
            }
            if (FAKE_MODE == 67) {
                context.setPageToggle(QStringLiteral("missing/child"), new PhosphorControl::PageToggle(this));
            }
            if (FAKE_MODE == 69) {
                context.setPageToggle(QStringLiteral("group"), new PhosphorControl::PageToggle(this));
            }
            qApp->setProperty("fakeToggle", QVariant::fromValue<QObject*>(toggle));
            qApp->setProperty("fakeNotice", QVariant::fromValue<QObject*>(notice));
            qApp->setProperty("fakeMessage", QVariant::fromValue<QObject*>(message));
            qApp->setProperty("fakeHeaderObject", QVariant::fromValue<QObject*>(headerObject));
        }
        if (FAKE_MODE == 54) {
            auto* const victim = new FakeDomain(this);
            victim->setObjectName(QStringLiteral("victim"));
            domain->addVictim(victim);
            context.registerDomain(victim);
            auto* const late = new FakeDomain(this);
            late->setObjectName(QStringLiteral("late"));
            context.registerDomain(late);
            late->deleteLater();
        }

        const auto& extensions = context.metadata().extensions;
        const QUrl sectionSource(QStringLiteral("qrc:/fake/Page.qml"));
        for (qsizetype i = 0; i < extensions.size(); ++i) {
            if (FAKE_MODE == 22 && i == extensions.size() - 1) {
                continue;
            }
            const QString local = extensions.at(i).id;
            QUrl source = sectionSource;
            if (i == 0 && FAKE_MODE == 26) {
                source = QUrl(QStringLiteral("Section.qml"));
            } else if (i == 0 && FAKE_MODE == 27) {
                source = QUrl(QStringLiteral("qrc:/fake/MissingSection.qml"));
            } else if (i == 0 && FAKE_MODE == 35) {
                source = QUrl();
            }
            if (i == 0 && FAKE_MODE == 24) {
                context.registerExtension(local, nullptr, source);
                continue;
            }
            if (i == 0 && FAKE_MODE == 25) {
                context.registerExtension(local, domain, source);
                continue;
            }
            if (i == 0 && FAKE_MODE == 28) {
                auto* const foreign = new FakeDomain(nullptr);
                foreign->moveToThread(otherThread());
                context.registerExtension(local, foreign, source);
                continue;
            }
            auto* const section = new FakeDomain(this);
            section->setObjectName(local);
            context.registerExtension(local, section, source);
            if (FAKE_MODE == 29 && i == 0) {
                domain->addVictim(section);
            }
            if (FAKE_MODE == 52 && i == 0) {
                section->deleteLater();
            }
            if (FAKE_MODE == 52 && i > 0 && i == extensions.size() - 1) {
                domain->addVictim(section);
            }
        }
        if (FAKE_MODE == 30 || FAKE_MODE == 31 || (FAKE_MODE >= 40 && FAKE_MODE <= 43)) {
            const QString path =
                FAKE_MODE == 31 ? QStringLiteral("relative.json") : qEnvironmentVariable("FAKE_CONFIG_PATH");
            PhosphorConfig::IBackend* nested = nullptr;
            PhosphorControl::ModuleContext::ConfigBackendFactory create = [&context, &path,
                                                                           &nested](const QString& file) {
                if (FAKE_MODE == 42) {
                    nested = context.configBackend(path, &makeConfigBackend);
                }
                return makeConfigBackend(file);
            };
            if (FAKE_MODE == 41) {
                create = nullptr;
            }
            PhosphorConfig::IBackend* backend = context.configBackend(path, create);
            if (FAKE_MODE == 42) {
                qApp->setProperty("fakeConfigNestedBackend",
                                  QVariant::fromValue<quintptr>(reinterpret_cast<quintptr>(nested)));
                qApp->setProperty("fakeConfigOuterBackend",
                                  QVariant::fromValue<quintptr>(reinterpret_cast<quintptr>(backend)));
                // The backend the nested call was given is in use from that
                // moment, so it is the one that has to go on working.
                backend = nested;
            }
            if (backend) {
                auto* const config = new ConfigDomain(backend, context.moduleId(), this);
                config->setObjectName(QStringLiteral("config"));
                context.registerDomain(config);
            }
            if (FAKE_MODE == 43) {
                context.registerDomain(nullptr);
            }
        }
        // The provider modes' metadata always declares a page, and 48's an
        // extension, but a fixture with neither must not crash the test.
        const bool providerMode = FAKE_MODE == 45 || FAKE_MODE == 46 || FAKE_MODE == 47 || FAKE_MODE == 48
            || FAKE_MODE == 51 || FAKE_MODE == 53;
        if (providerMode && (pages.isEmpty() || (FAKE_MODE == 48 && extensions.isEmpty()))) {
            qWarning("fakemodule: search provider mode %d needs a page and, for 48, an extension", FAKE_MODE);
            return;
        }
        if (FAKE_MODE == 45 || FAKE_MODE == 46 || FAKE_MODE == 47 || FAKE_MODE == 53) {
            using PhosphorControl::SearchEntry;
            QVector<SearchEntry> entries;
            const auto& first = pages.first();
            SearchEntry entity;
            entity.kind = SearchEntry::Kind::Entity;
            entity.pageId = FAKE_MODE == 46 ? QStringLiteral("elsewhere:page") : context.pageId(first.id);
            entity.anchor = QStringLiteral("rule:42");
            entity.title = QStringLiteral("Dynamic entity");
            entries.append(entity);
            if (FAKE_MODE != 53) {
                SearchEntry setting;
                setting.kind = SearchEntry::Kind::Setting;
                setting.pageId = context.pageId(first.id);
                setting.anchor = first.anchors.value(0);
                setting.title = QStringLiteral("Dynamic setting");
                entries.append(setting);
            }
            if (FAKE_MODE == 53) {
                if (!m_objectProvider) {
                    m_objectProvider = new ObjectProvider(entries, this);
                }
                qApp->setProperty("fakeProviderObject", QVariant::fromValue<QObject*>(m_objectProvider.data()));
                context.registerSearchProvider(m_objectProvider.data());
            } else {
                if (!m_provider) {
                    m_provider = std::make_unique<FakeProvider>(entries);
                }
                context.registerSearchProvider(m_provider.get());
            }
            if (FAKE_MODE == 47) {
                context.registerDomain(nullptr);
            }
        }
        if (FAKE_MODE == 51) {
            auto* const foreign = new ObjectProvider({}, nullptr);
            foreign->moveToThread(otherThread());
            context.registerSearchProvider(foreign);
            auto* const doomed = new ObjectProvider({}, this);
            context.registerSearchProvider(doomed);
            delete doomed;
        }
        if (FAKE_MODE == 48) {
            using PhosphorControl::SearchEntry;
            const auto& first = pages.first();
            const QString extended = extensions.first().target;
            QVector<SearchEntry> entries;
            SearchEntry unlisted;
            unlisted.kind = SearchEntry::Kind::Setting;
            unlisted.pageId = context.pageId(first.id);
            unlisted.anchor = QStringLiteral("nope");
            unlisted.title = QStringLiteral("Unlisted anchor");
            entries.append(unlisted);
            SearchEntry section;
            section.kind = SearchEntry::Kind::Section;
            section.pageId = extended;
            section.anchor = QStringLiteral("speed");
            section.title = QStringLiteral("Extended section");
            entries.append(section);
            SearchEntry gone;
            gone.kind = SearchEntry::Kind::Setting;
            gone.pageId = extended;
            gone.anchor = QStringLiteral("gone");
            gone.title = QStringLiteral("Extended setting");
            entries.append(gone);
            SearchEntry own;
            own.kind = SearchEntry::Kind::Section;
            own.pageId = extended;
            own.anchor = context.moduleId() + QLatin1Char(':') + extensions.first().id;
            own.title = QStringLiteral("Own section");
            entries.append(own);
            SearchEntry missing;
            missing.kind = SearchEntry::Kind::Section;
            missing.pageId = extended;
            missing.anchor = context.moduleId() + QStringLiteral(":missing");
            missing.title = QStringLiteral("Missing section");
            entries.append(missing);
            SearchEntry action;
            action.kind = SearchEntry::Kind::Action;
            action.actionId = QStringLiteral("open-wizard");
            action.title = QStringLiteral("Open the wizard");
            entries.append(action);
            SearchEntry entity;
            entity.kind = SearchEntry::Kind::Entity;
            entity.pageId = context.pageId(first.id);
            entity.title = QStringLiteral("Unanchored entity");
            entries.append(entity);
            if (!m_provider) {
                m_provider = std::make_unique<FakeProvider>(entries);
            }
            context.registerSearchProvider(m_provider.get());
        }
        if (FAKE_MODE == 49) {
            if (!m_provider) {
                m_provider = std::make_unique<FakeProvider>(QVector<PhosphorControl::SearchEntry>());
            }
            context.registerSearchProvider(nullptr);
            context.registerSearchProvider(m_provider.get());
            context.registerSearchProvider(m_provider.get());
        }
        if (FAKE_MODE == 23 && !extensions.isEmpty()) {
            context.registerExtension(QStringLiteral("undeclared"), new FakeDomain(this), sectionSource);
            context.registerExtension(extensions.first().id, new FakeDomain(this), sectionSource);
        }
        if (FAKE_MODE == 77) {
            context.registerHeaderControl(QUrl(QStringLiteral("qrc:/fake/Page.qml")), nullptr, 5);
            context.registerPageAliases({
                {QStringLiteral("load-alias"), context.pageId(QStringLiteral("general"))},
                {QStringLiteral("load-alias#sec"),
                 context.pageId(QStringLiteral("general")) + QStringLiteral("#custom:sec")},
            });
            context.registerShortcutReference(PhosphorControl::ShortcutReferenceEntry{
                QStringLiteral("Custom"), QStringLiteral("Ctrl+K"), QStringLiteral("Run action"), 1});
            auto* const dyn = new FakeShortcutProvider(QStringLiteral("fakeShortcutKey_load"),
                                                       QStringLiteral("Loaded dynamic"), 2, this);
            qApp->setProperty("fakeShortcutProviderObject", QVariant::fromValue<QObject*>(dyn));
            context.registerShortcutReferenceProvider(dyn);
        }
        if (FAKE_MODE == 78) {
            PhosphorControl::ReleaseNotesSource notes;
            notes.releaseFilePath = qEnvironmentVariable("FAKE_RELEASE_NOTES_PATH");
            notes.stateFilePath = qEnvironmentVariable("FAKE_RELEASE_STATE_PATH");
            notes.appVersion = qEnvironmentVariable("FAKE_RELEASE_VERSION");
            notes.issuesUrl = qEnvironmentVariable("FAKE_RELEASE_ISSUES_URL");
            context.registerReleaseNotes(notes);
        }
        if (FAKE_MODE == 79) {
            context.registerHeaderControl(QUrl(QStringLiteral("qrc:/fake/MissingHeaderControl.qml")), nullptr, 0);
        }
        if (FAKE_MODE == 80) {
            const QString seqProp = QStringLiteral("fakeShortcutSeq_") + context.moduleId();
            const QString seq = qApp->property(seqProp.toUtf8().constData()).toString();
            auto* const tableDomain = new FakeShortcutTableDomain(
                context.moduleId(), seq.isEmpty() ? QStringLiteral("Meta+Alt+1") : seq, this);
            context.registerDomain(tableDomain);
            context.registerShortcutTableProvider(tableDomain, tableDomain->notifier());

            PhosphorControl::ConfigFileEntry cfg;
            const QString ownerProp = QStringLiteral("fakeConfigOwnerId_") + context.moduleId();
            const QString customOwner = qApp->property(ownerProp.toUtf8().constData()).toString();
            if (!customOwner.isEmpty()) {
                cfg.ownerId = customOwner;
            }
            cfg.filePath = QStringLiteral("/tmp/module-%1.json").arg(context.moduleId());
            cfg.canOpen = true;
            context.registerConfigFile(cfg);
            const QString errProp = QStringLiteral("fakeConfigError_") + context.moduleId();
            const QString err = qApp->property(errProp.toUtf8().constData()).toString();
            if (!err.isEmpty()) {
                context.updateConfigFileError(cfg.filePath, err);
            }
        }
        if (FAKE_MODE == 81) {
            const QString errProp = QStringLiteral("fakeConfigErrorOnLoad_") + context.moduleId();
            const QString err = qApp->property(errProp.toUtf8().constData()).toString();
            if (!err.isEmpty()) {
                context.updateConfigFileError(QStringLiteral("/tmp/prepared-%1.json").arg(context.moduleId()), err);
            }
        }
    }

private:
    std::unique_ptr<FakeProvider> m_provider;
    QPointer<ObjectProvider> m_objectProvider;
    std::unique_ptr<DynamicProvider> m_dynamicProvider;
    QPointer<PhosphorControl::SearchProviderNotifier> m_notifier;
    QPointer<FakeShortcutProvider> m_shortcutProvider;
    QPointer<FakeShortcutTableDomain> m_shortcutTableDomain;
};

#include "fakemodule.moc"
