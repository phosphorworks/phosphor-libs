// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorFsLoader/SettingsFile.h>
#include <PhosphorFsLoader/WatchedFileSet.h>
#include <PhosphorFsLoader/phosphorfsloader_export.h>

#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QTimer>

namespace PhosphorFsLoader {

/**
 * @brief Follow one JSON settings file that a user can edit by hand.
 *
 * `WatchedFileSet` tells that the file changed. This class reads the file and tells what the change means:
 *
 *   • A file that can be read gives `settingsRead` at once.
 *   • A file that cannot be read, or that is gone, can be a save that is not complete. Some editors empty or remove
 *     the file before they write it. The class waits until the file did not change for the mistake delay, and reads
 *     the file again. Only then it gives `mistakeFound` or `fileRemoved`.
 *   • Each faulty save gives one `mistakeFound`, also when the mistake is the same as before. A change
 *     of the owner or the permissions counts as a save.
 *
 * It does not read the file when it starts. Make the watcher first, and read the file after that with
 * `readSettingsFile()`. Then no change between the two is lost. When that first read fails, use the defaults and call
 * `recheck()`: a mistake at the start then has the same wait and the same hold.
 *
 * A write of the program itself gives `settingsRead` too. Compare the settings before you apply them.
 *
 * A slot that deletes the watcher must use `deleteLater()`. Use it on one thread, as `WatchedFileSet`.
 */
class PHOSPHORFSLOADER_EXPORT SettingsFileWatcher : public QObject
{
    Q_OBJECT

public:
    static constexpr int DefaultMistakeDelayMs = 1000;

    explicit SettingsFileWatcher(const QString& path, QObject* parent = nullptr);
    ~SettingsFileWatcher() override;

    /// The watched file as a clean absolute path.
    [[nodiscard]] QString path() const;

    /// While the watcher is held, it reads nothing and gives no signal, for example because the session is locked.
    /// When the hold ends, it reads the file one time if the file changed, and gives only what is true then.
    void setHeld(bool held);
    [[nodiscard]] bool isHeld() const;

    /// Handle the file as if it changed now.
    void recheck();

    /// The time without a change after which a mistake counts. A value below 0 is 0.
    void setMistakeDelay(int ms);
    [[nodiscard]] int mistakeDelay() const;

    /// The debounce of the file watch (see `WatchedFileSet::setDebounceInterval()`).
    void setDebounceInterval(int ms);

Q_SIGNALS:
    /// The file changed, and it can be read.
    void settingsRead(const QJsonObject& settings);
    /// The file changed, and it still cannot be read after the mistake delay.
    void mistakeFound(const PhosphorFsLoader::SettingsFileMistake& mistake);
    /// The file is still gone after the mistake delay.
    void fileRemoved();

private:
    void onFileChanged();
    void read();
    void onMistakeDelayElapsed();

    WatchedFileSet m_files;
    /// Runs while the file cannot be read. Each change of the file starts it again.
    QTimer m_mistakeTimer;
    bool m_isHeld = false;
    /// The file changed, and no signal told it yet.
    bool m_isUnread = false;
    /// onFileChanged() ran since recheck() cleared this. Only recheck() reads it.
    bool m_isTold = false;
};

} // namespace PhosphorFsLoader
