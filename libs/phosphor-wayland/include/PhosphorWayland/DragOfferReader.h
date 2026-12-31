// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QObject>
#include <QString>

#include <expected>
#include <memory>

QT_BEGIN_NAMESPACE
class QDropEvent;
class QWindow;
QT_END_NAMESPACE

namespace PhosphorWayland {

/**
 * @brief Reads what another program drags over a window, before the drop and with no wait in the GUI thread.
 *
 * `QMimeData::data()` reads the content of a drag in the GUI thread, and stops the program for as long as the other
 * one needs. This class asks for the content from the same offer, and a thread reads it. Qt keeps the drag: it accepts,
 * refuses and finishes it as without this class. Qt reads the content a second time when the program also calls
 * `data()`, `urls()` or a similar function of the `QMimeData`, so do not call them for such a drag.
 *
 * To know the content before the drop, call `read()` for each `QEvent::DragEnter` of the window. Refuse the drag in
 * the moves until the answer comes, and accept it as a copy after that. Qt sends the new answer with the next move.
 * Call `answerOnlyCopy()` for each event that you accept.
 * Ask `isReadOf()` in each move and in the drop, because a drag can also come without an enter or go without a leave.
 *
 * Qt has no public function for the offer of a drag. This class works only with the exact version of Qt that the
 * library was built with, and only on the Wayland platform of Qt. `isSupported()` tells that before a drag, so that a
 * program can refuse it with no sign on the screen.
 *
 * Threading: every method MUST be called from the GUI thread.
 */
class PHOSPHORWAYLAND_EXPORT DragOfferReader : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(DragOfferReader)

public:
    enum class End {
        Complete, ///< The other program closed its end. This is also so when it stopped in the middle.
        TooLarge, ///< The content has more bytes than the limit.
        Failed, ///< The system could not read.
        Canceled, ///< The drag or the window went away, or the program ended the read.
    };
    Q_ENUM(End)

    /// Reads the drags over @p window. One object is for one window. A subclass of QWindow that uses the answers itself
    /// must have the reader as a member, and not as a child. The end of the window ends the read, and Qt deletes the
    /// children only after the members of the subclass.
    explicit DragOfferReader(QWindow* window, QObject* parent = nullptr);

    /// Ends the running read. Its answer does not come.
    ~DragOfferReader() override;

    /// True when this class can read a drag. It does not change while the program runs with one platform of Qt. With
    /// another version of Qt than the one of the build, the first call writes one warning.
    [[nodiscard]] static bool isSupported();

    /// Asks the other program for its content as @p mimeType. @p event is the enter, or a move, of the window. The
    /// answer comes with `readFinished()` and the id that this function returns. The ids of an object are not zero and
    /// never repeat. Without a read it returns the reason, one short English sentence for the log.
    ///
    /// @p mimeType is a type as the source names it. `QMimeData::formats()` has other names for some types: a source
    /// that offers only `text/x-moz-url` has no `text/uri-list` here.
    ///
    /// A content with more than @p maxBytes ends the read. A limit above 100 MiB counts as 100 MiB, and one below zero
    /// gives no read.
    ///
    /// There is no read of a drag that allows no copy. A target that takes such a drag as a copy still tells the other
    /// program "move", because Qt changes the answer, and that program can then delete its files. Refuse this drag.
    ///
    /// Each started read gets one `readFinished()`, never before this function returns. The read ends as `Canceled`
    /// when the drag leaves or drops, when the window hides, goes away or gets a modal window above it, with
    /// `cancel()`, and with the next `read()` that starts. An event filter that takes such an event before this object
    /// also takes the end.
    [[nodiscard]] std::expected<quint64, QString> read(const QDropEvent& event, const QString& mimeType,
                                                       qint64 maxBytes);

    /// Ends the running read. `readFinished()` comes before this function returns. Nothing happens without a read.
    void cancel();

    /// True when the last read is @p id and @p event belongs to the drag that it read. Do not use the content of a read
    /// for an event where this is false. After a modal window, Qt can give the moves of a new drag without an enter.
    [[nodiscard]] bool isReadOf(quint64 id, const QDropEvent& event) const;

    /// Tells the compositor that this window can only copy, directly after Qt answered @p event. Call it in the handler
    /// of each enter and each move that you accept as a copy.
    ///
    /// Qt always answers with all actions of the source, and only prefers "copy". A compositor that looks at the keys
    /// first then tells the source "move" while the user holds Shift, and the source can delete its files. A compositor
    /// that follows the preferred action of the target needs no call.
    ///
    /// Qt repeats its answer after each move that the window accepts, and sends it before this one. A release between
    /// the two can still make the source hear "move". Qt has no public function that closes this gap.
    ///
    /// Nothing happens for a drag that is not the one of the last `read()`, for a drop, and when the source allows only
    /// a copy. The next enter or move ends the call, so another item of the window can still take the drag as a move.
    /// Run no event loop in the handler: the answer of Qt would then come last.
    ///
    /// Call it in the handler of the window or of an item. No event filter may take an enter, a move or a drop before
    /// this object, or call this function. The call would then have no effect, or its answer would come too late.
    void answerOnlyCopy(const QDropEvent& event);

    /// True when the last line of @p list, a `text/uri-list`, has its line end. A program that stopped in the middle
    /// gives a list that `End::Complete` cannot tell from a whole one, and here it mostly ends in a cut line. Ask this
    /// before you move or delete the files of a list. Qt and GTK end each line. Chromium does not end the last one, so
    /// its lists also give false. A list that was cut exactly between two lines gives true.
    [[nodiscard]] static bool endsWithLineEnd(QByteArrayView list);

Q_SIGNALS:
    /// The end of the read @p id. @p data is empty when @p end is not `Complete`. A slot can delete this object,
    /// but not the window: use `deleteLater()` for that one, because Qt can be in the middle of an event of it.
    void readFinished(quint64 id, PhosphorWayland::DragOfferReader::End end, const QByteArray& data);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
