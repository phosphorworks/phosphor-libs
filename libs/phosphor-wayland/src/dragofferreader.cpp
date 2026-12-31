// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/DragOfferReader.h>

#include "clipboardpipereader.h"
#include "qtwaylanddisplay_internal.h"

#include <QCoreApplication>
#include <QDropEvent>
#include <QLoggingCategory>
#include <QMimeData>
#include <QPointer>
#include <QScopedPointer>
#include <QSocketNotifier>
#include <QWindow>
#include <QtWaylandClient/private/qwaylanddatadevice_p.h>
#include <QtWaylandClient/private/qwaylanddataoffer_p.h>
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <optional>
#include <utility>

// The version of Qt whose headers give the place of the member below. A test sets another one.
#ifndef PHOSPHORWAYLAND_DRAG_OFFER_QT_VERSION
#define PHOSPHORWAYLAND_DRAG_OFFER_QT_VERSION QT_VERSION_STR
#endif

namespace PhosphorWayland {

namespace {

Q_LOGGING_CATEGORY(lcDragOffer, "phosphorwayland.dragoffer")

constexpr qint64 kMaxReadBytes = 100LL * 1024 * 1024;

using QtWaylandClient::QWaylandDataDevice;
using QtWaylandClient::QWaylandDataOffer;
using QtWaylandClient::QWaylandMimeData;

// Qt keeps the offer of the current drag in a private member, and it does not export QWaylandDataDevice::dragOffer().
// The types that the source offered are in a second one: QMimeData::formats() has other names for some of them. The
// rules of C++ let an explicit instantiation name a private member, so this needs no cast and no number for the place.
// When a new Qt changes the name or the type of a member, this file does not compile. Then read the drag code of that
// Qt again.
struct DragOfferTag
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    using Pointer = std::unique_ptr<QWaylandDataOffer>;
#else
    using Pointer = QScopedPointer<QWaylandDataOffer>;
#endif
    using Member = Pointer QWaylandDataDevice::*;
    friend Member privateMember(DragOfferTag);
};

struct OfferedTypesTag
{
    using Member = QStringList QWaylandMimeData::*;
    friend Member privateMember(OfferedTypesTag);
};

template<typename Tag, typename Tag::Member member>
struct PrivateMember
{
    friend typename Tag::Member privateMember(Tag)
    {
        return member;
    }
};

template struct PrivateMember<DragOfferTag, &QWaylandDataDevice::m_dragOffer>;
template struct PrivateMember<OfferedTypesTag, &QWaylandMimeData::m_types>;

/// The private symbols of Qt have no version that the loader compares, so a program also starts with a Qt where the
/// member can have another place. Any other version is then too much of a risk, also a newer patch release.
bool hasQtOfTheBuild()
{
    static const bool isSame = [] {
        if (qstrcmp(qVersion(), PHOSPHORWAYLAND_DRAG_OFFER_QT_VERSION) == 0) {
            return true;
        }
        qCWarning(lcDragOffer,
                  "No drag from another program can be read: this library was built with Qt %s and runs with Qt %s.",
                  PHOSPHORWAYLAND_DRAG_OFFER_QT_VERSION, qVersion());
        return false;
    }();
    return isSame;
}

/// Qt itself makes a QWaylandMimeData for each offer. The undefined behavior sanitizer cannot check this cast: Qt does
/// not export the type information of the class, and a build with the check does not link.
__attribute__((no_sanitize("vptr"))) bool isOffered(QWaylandDataOffer& offer, const QString& mimeType)
{
    return (static_cast<QWaylandMimeData*>(offer.mimeData())->*privateMember(OfferedTypesTag{})).contains(mimeType);
}

/// The offer of the drag that has @p content. Null when no other program gives it.
QWaylandDataOffer* offerOf(const QMimeData* content)
{
    for (QtWaylandClient::QWaylandInputDevice* const seat : qtWaylandDisplay()->inputDevices()) {
        QWaylandDataDevice* const device = seat->dataDevice();
        if (!device) {
            continue;
        }
        QWaylandDataOffer* const offer = (device->*privateMember(DragOfferTag{})).get();
        // Also for a drag of this program, Qt has an offer, but the event has the content of the QDrag.
        if (offer && offer->mimeData() == content) {
            return offer;
        }
    }
    return nullptr;
}

} // namespace

class DragOfferReader::Private
{
public:
    explicit Private(DragOfferReader* self)
        : owner(self)
    {
    }

    bool ensureReader();
    void takeResult();
    void finish(End end, const QByteArray& data = {});
    void sendOnlyCopy();

    /// Gets its event when Qt has sent its own answer.
    struct AfterAnswer : QObject
    {
        explicit AfterAnswer(Private* self)
            : d(self)
        {
        }
        void customEvent(QEvent*) override
        {
            d->sendOnlyCopy();
        }
        Private* const d;
    };

    DragOfferReader* const owner;
    std::unique_ptr<ClipboardPipeReader> reader;
    std::unique_ptr<QSocketNotifier> results; // after the reader, whose file it watches
    QPointer<const QMimeData> content; ///< Of the last read.
    quint64 lastId = 0;
    quint64 runningId = 0; ///< Zero without a read.
    QPointer<const QMimeData> onlyCopy; ///< Of the drag that waits for sendOnlyCopy(). Null without one.
    /// The offer that owns onlyCopy, so it lives as long. A Qt after 6.12.1 takes it away from offerOf() for the drop.
    QWaylandDataOffer* onlyCopyOffer = nullptr;
    AfterAnswer afterAnswer{this};
};

DragOfferReader::DragOfferReader(QWindow* window, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>(this))
{
    if (window) {
        window->installEventFilter(this);
        connect(window, &QObject::destroyed, this, &DragOfferReader::cancel);
    }
}

DragOfferReader::~DragOfferReader() = default;

bool DragOfferReader::isSupported()
{
    return qtWaylandDisplay() && hasQtOfTheBuild();
}

std::expected<quint64, QString> DragOfferReader::read(const QDropEvent& event, const QString& mimeType, qint64 maxBytes)
{
    if (maxBytes < 0) {
        return std::unexpected(QStringLiteral("The size limit of the read is below zero."));
    }
    if (event.type() == QEvent::Drop) {
        return std::unexpected(QStringLiteral("The drag dropped already."));
    }
    if (!isSupported()) {
        return std::unexpected(QStringLiteral("A drag from another program cannot be read here."));
    }
    QWaylandDataOffer* const offer = offerOf(event.mimeData());
    if (!offer) {
        return std::unexpected(QStringLiteral("The drag comes from no other program."));
    }
    if (!event.possibleActions().testFlag(Qt::CopyAction)) {
        return std::unexpected(QStringLiteral("The other program does not allow a copy."));
    }
    if (!isOffered(*offer, mimeType)) {
        return std::unexpected(QStringLiteral("The drag has no %1.").arg(mimeType));
    }
    if (!d->ensureReader()) {
        return std::unexpected(QStringLiteral("The system gives no thread for the read: %1.")
                                   .arg(QString::fromLocal8Bit(strerror(errno))));
    }
    const std::expected<ClipboardPipeReader::Ends, int> pipe = ClipboardPipeReader::makePipe();
    if (!pipe) {
        return std::unexpected(QStringLiteral("The system gives no pipe for the read: %1.")
                                   .arg(QString::fromLocal8Bit(strerror(pipe.error()))));
    }
    offer->startReceiving(mimeType, pipe->write);
    ::close(pipe->write); // the request has its own copy
    const quint64 id = ++d->lastId;
    const quint64 before = std::exchange(d->runningId, id);
    d->content = event.mimeData();
    d->reader->add(id, pipe->read, std::min(maxBytes, kMaxReadBytes));
    if (before != 0) {
        d->reader->cancel(before);
        // The slot must not run before the caller has the new id, and it can delete this object.
        QMetaObject::invokeMethod(
            this,
            [this, before] {
                Q_EMIT readFinished(before, End::Canceled, {});
            },
            Qt::QueuedConnection);
    }
    return id;
}

void DragOfferReader::cancel()
{
    if (d->runningId != 0) {
        d->reader->cancel(d->runningId);
        d->finish(End::Canceled);
    }
}

bool DragOfferReader::isReadOf(quint64 id, const QDropEvent& event) const
{
    // Qt deletes the content with its drag, so another drag at the same address does not look like it.
    return id != 0 && id == d->lastId && d->content && d->content == event.mimeData();
}

void DragOfferReader::answerOnlyCopy(const QDropEvent& event)
{
    if (event.type() == QEvent::Drop || !d->content || d->content != event.mimeData()) {
        return;
    }
    // Without another action, the answer of Qt is already this one.
    if (event.possibleActions() == Qt::CopyAction || !event.possibleActions().testFlag(Qt::CopyAction)) {
        return;
    }
    d->onlyCopyOffer = offerOf(event.mimeData());
    if (!d->onlyCopyOffer || d->onlyCopyOffer->version() < WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION) {
        return;
    }
    d->onlyCopy = event.mimeData();
    // Qt answers when the handler of the event returned. The priority keeps the time between the two answers short.
    QCoreApplication::postEvent(&d->afterAnswer, new QEvent(QEvent::User), Qt::HighEventPriority);
}

bool DragOfferReader::endsWithLineEnd(QByteArrayView list)
{
    return list.endsWith('\n');
}

bool DragOfferReader::eventFilter(QObject*, QEvent* event)
{
    switch (event->type()) {
    case QEvent::DragEnter:
    case QEvent::DragMove:
        // Qt answers this event too, and another item can take it.
        d->onlyCopy = nullptr;
        break;
    case QEvent::Drop:
        // Qt answered the last move, and finishes the drag after this event. No answer is allowed then.
        d->sendOnlyCopy();
        break;
    default:
        break;
    }
    switch (event->type()) {
    case QEvent::DragLeave:
    case QEvent::Drop: // The answer to a drop cannot wait, and no leave comes after it.
    case QEvent::Hide:
    case QEvent::WindowBlocked: // Below a modal window, no leave comes.
        cancel();
        break;
    default:
        break;
    }
    // A slot can have deleted this object.
    return false;
}

bool DragOfferReader::Private::ensureReader()
{
    if (reader) {
        return true;
    }
    reader = ClipboardPipeReader::create();
    if (!reader) {
        return false;
    }
    results = std::make_unique<QSocketNotifier>(reader->resultFd(), QSocketNotifier::Read);
    QObject::connect(results.get(), &QSocketNotifier::activated, owner, [this] {
        takeResult();
    });
    // A new connection to the compositor ends each drag without a leave.
    QObject::connect(qtWaylandDisplay(), &QtWaylandClient::QWaylandDisplay::connected, owner, &DragOfferReader::cancel);
    return true;
}

void DragOfferReader::Private::takeResult()
{
    const std::optional<ClipboardPipeReader::Result> result = reader->takeResult();
    // A canceled read can still have a result, and its answer was already given.
    if (!result || result->id != runningId) {
        return;
    }
    switch (result->end) {
    case ClipboardPipeReader::End::Complete:
        finish(End::Complete, result->data);
        break;
    case ClipboardPipeReader::End::TooLarge:
        finish(End::TooLarge);
        break;
    case ClipboardPipeReader::End::Failed:
        qCWarning(lcDragOffer) << "the read of a drag failed:" << strerror(result->error);
        finish(End::Failed);
        break;
    }
}

void DragOfferReader::Private::sendOnlyCopy()
{
    if (!std::exchange(onlyCopy, nullptr)) {
        return;
    }
    onlyCopyOffer->set_actions(WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    // Qt does it too, but only after the other events that wait.
    wl_display_flush(qtWaylandDisplay()->wl_display());
}

/// Last in each caller, because a slot can delete the owner.
void DragOfferReader::Private::finish(End end, const QByteArray& data)
{
    const quint64 id = std::exchange(runningId, 0);
    Q_EMIT owner->readFinished(id, end, data);
}

} // namespace PhosphorWayland
