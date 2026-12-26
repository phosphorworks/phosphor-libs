// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/SettingsFileWatcher.h>

#include <QFileInfo>

namespace PhosphorFsLoader {

SettingsFileWatcher::SettingsFileWatcher(const QString& path, QObject* parent)
    : QObject(parent)
{
    m_mistakeTimer.setSingleShot(true);
    m_mistakeTimer.setInterval(DefaultMistakeDelayMs);
    connect(&m_mistakeTimer, &QTimer::timeout, this, &SettingsFileWatcher::onMistakeDelayElapsed);
    connect(&m_files, &WatchedFileSet::filesChanged, this, &SettingsFileWatcher::onFileChanged);
    m_files.setPaths({path});
}

SettingsFileWatcher::~SettingsFileWatcher() = default;

QString SettingsFileWatcher::path() const
{
    return m_files.paths().value(0);
}

void SettingsFileWatcher::setHeld(bool held)
{
    if (m_isHeld == held) {
        return;
    }
    if (!held) {
        // In the hold, this only tells if there is a save that was not read. Then the debounce does not tell it again.
        m_files.checkNow();
    }
    m_isHeld = held;
    if (held) {
        m_mistakeTimer.stop();
    } else if (m_isUnread) {
        read();
    }
}

bool SettingsFileWatcher::isHeld() const
{
    return m_isHeld;
}

void SettingsFileWatcher::setMistakeDelay(int ms)
{
    m_mistakeTimer.setInterval(qMax(0, ms));
}

int SettingsFileWatcher::mistakeDelay() const
{
    return m_mistakeTimer.interval();
}

void SettingsFileWatcher::setDebounceInterval(int ms)
{
    m_files.setDebounceInterval(ms);
}

void SettingsFileWatcher::recheck()
{
    // A save that the watch did not tell yet goes through onFileChanged() here, and the debounce does not tell it
    // again.
    m_isTold = false;
    m_files.checkNow();
    if (!m_isTold) {
        onFileChanged();
    }
}

void SettingsFileWatcher::onFileChanged()
{
    m_isTold = true;
    m_isUnread = true;
    if (!m_isHeld) {
        read();
    }
}

void SettingsFileWatcher::read()
{
    if (const auto settings = readSettingsFile(path())) {
        // Before the signal, because a slot can start a hold.
        m_mistakeTimer.stop();
        m_isUnread = false;
        Q_EMIT settingsRead(*settings);
    } else {
        m_mistakeTimer.start();
    }
}

void SettingsFileWatcher::onMistakeDelayElapsed()
{
    const bool exists = QFileInfo::exists(path());
    const auto settings = readSettingsFile(path());
    // Only after the read: a save that came before the end of the read, and that the watch did not tell yet, has a
    // delay of its own.
    m_files.checkNow();
    if (!m_isUnread || m_isHeld || m_mistakeTimer.isActive()) {
        return;
    }
    m_isUnread = false;
    if (settings) {
        Q_EMIT settingsRead(*settings);
    } else if (!exists) {
        Q_EMIT fileRemoved();
    } else {
        Q_EMIT mistakeFound(settings.error());
    }
}

} // namespace PhosphorFsLoader
