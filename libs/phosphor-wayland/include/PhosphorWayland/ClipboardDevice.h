// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QByteArray>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include <expected>
#include <memory>

namespace PhosphorWayland {

/**
 * @brief Client-side data-control device: `ext_data_control_device_v1`, or
 * `zwlr_data_control_device_v1` on a compositor that has only the older protocol.
 *
 * Watches the session's clipboard selection (independent of keyboard focus, the
 * point of data-control), reports which MIME types the current selection
 * offers, reads the selection content on demand, and can take ownership of the
 * selection to re-offer data (paste a history entry back). This is the
 * foundation primitive a clipboard-history service composes; it carries no
 * policy, persistence, or model of its own.
 *
 * A process can have more than one device. They share the binding of the protocol
 * global, and each one costs this:
 * - It gets the news of each selection, so the compositor sends that once for each
 *   device. A content that two devices read is also sent twice.
 * - From its first read on, it has a thread of its own.
 * - It knows only its own selection. The one of another device in the same process
 *   counts as the selection of another client, also for `ownsSelection()` and
 *   `clearSelection()`.
 *
 * So use one device where the parts of a program can share it.
 *
 * Threading: every method MUST be called from the GUI thread.
 *
 * Reads are asynchronous: `read()` and `receive()` return immediately and the bytes
 * arrive later via `readFinished()` and `dataReceived()`. A thread of the device reads the pipe, from the
 * first read on, so a large or slow producer never blocks the UI. That is also
 * so when this program owns the clipboard through Qt, which writes its content in
 * the GUI thread.
 */
class PHOSPHORWAYLAND_EXPORT ClipboardDevice : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ClipboardDevice)

public:
    explicit ClipboardDevice(QObject* parent = nullptr);
    ~ClipboardDevice() override;

    /// True iff the compositor advertises `ext_data_control_manager_v1` or
    /// `zwlr_data_control_manager_v1`. The device uses the ext protocol when the
    /// compositor has both. The constructor still succeeds when unsupported,
    /// but the device signals nothing.
    static bool isSupported();

    /// MIME types offered by the current clipboard selection, or an empty list
    /// when the selection is cleared (or the protocol is unsupported).
    [[nodiscard]] QStringList mimeTypes() const;

    /// Asynchronously read the current clipboard selection as @p mimeType. The
    /// result arrives via `dataReceived(mimeType, data)`. @p data is empty on
    /// failure, or when the selection does not offer @p mimeType. In these cases
    /// the signal can also come before this function returns.
    ///
    /// Each call gets one answer in the GUI thread, unless the device ends first. A
    /// change of the selection does not stop a read: its answer still comes, with
    /// the old content or with none. Two reads of the same type at one time cannot
    /// be told apart, because the answer has only the type and can come in another
    /// order. Use `read()` for this, or wait for the first answer.
    void receive(const QString& mimeType);

    /// Asynchronously read the current clipboard selection as @p mimeType. The result
    /// arrives via `readFinished()` with the id that this function returns. The ids of
    /// a device are not zero and never repeat. Without a read it returns the reason,
    /// one short English sentence for the log.
    ///
    /// A content with more than @p maxBytes ends the read as a failure. A limit above
    /// 100 MiB counts as 100 MiB, and one below zero gives no read.
    ///
    /// Each started read gets one `readFinished()` in the GUI thread, never before this
    /// function returns, unless `cancelRead()` or the end of the device comes first. A
    /// change of the selection does not stop it. The other program can also wait
    /// forever in the middle of its content, and only `cancelRead()` ends such a read.
    [[nodiscard]] std::expected<quint64, QString> read(const QString& mimeType, qint64 maxBytes);

    /// End the read @p id. After this call it gets no `readFinished()`, also when its
    /// content was already there. The other program then finds that nobody reads. An
    /// id with no running read does nothing.
    void cancelRead(quint64 id);

    /// True from `setSelection()` until the compositor tells that another client took
    /// the clipboard, or until `clearSelection()` or the end of the seat. Another client can already have
    /// taken it a moment ago.
    [[nodiscard]] bool ownsSelection() const;

    /// Clear the clipboard when it still has the selection of this device. The
    /// selection of another client stays, also when it came a moment ago.
    void clearSelection();

    /// Take ownership of the clipboard selection, offering @p data keyed by MIME
    /// type; when a client pastes, the bytes for the requested type are written.
    /// Replaces any previous selection this device set, with no empty clipboard
    /// between them. Pass at least one type.
    void setSelection(const QMap<QString, QByteArray>& data);

Q_SIGNALS:
    /// The clipboard selection changed; @p mimeTypes lists the offered types
    /// (empty when the selection was cleared).
    void selectionChanged(const QStringList& mimeTypes);

    /// Asynchronous result of `receive()`. @p data is empty on failure.
    void dataReceived(const QString& mimeType, const QByteArray& data);

    /// The end of the read @p id of `read()`. @p ok is false, and @p data is empty,
    /// when the read failed, when the content was above the limit, or when the seat
    /// went away. The protocol tells no fault of the other program: @p ok is also true
    /// when that program stopped in the middle, or when the selection was already gone
    /// and @p data is empty for that reason.
    void readFinished(quint64 id, bool ok, const QByteArray& data);

private:
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
