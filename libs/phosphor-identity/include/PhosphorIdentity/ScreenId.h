// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

// Compositor-portable EDID parsing + screen-ID format helpers.
//
// Header-only inline so PhosphorIdentity stays INTERFACE — the cross-
// process consumers (KWin effect, Wayfire plugin, daemon) all share one
// definition without anyone shipping an extra .so. The function-local
// static caches are guaranteed unique across translation units by the
// C++17 inline-function-static rule.

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QIODevice>
#include <QLatin1Char>
#include <QLatin1String>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QThread>

#include <charconv>
#include <cstdint>
#include <cstring>

namespace PhosphorIdentity {

/**
 * @brief Compositor-agnostic EDID parsing and screen-ID construction.
 *
 * Owns the canonical "manufacturer:model:serial" wire format used by
 * every Phosphor consumer that refers to a physical screen across
 * processes. Daemon (via QScreen properties) and compositor plugins
 * (via wlr_output / KWin::Output) feed in their own raw fields and
 * get back byte-identical IDs.
 *
 * EDID header format (VESA E-EDID 1.3+, sysfs blob /sys/class/drm/.../edid):
 *   Bytes 0-7   : magic header (00 FF FF FF FF FF FF 00)
 *   Bytes 8-9   : manufacturer ID
 *   Bytes 10-11 : product code
 *   Bytes 12-15 : serial number (little-endian uint32)
 *
 * Threading: the sysfs cache is accessed without synchronization; every
 * function MUST be called from the GUI / main thread.
 */
namespace ScreenId {

namespace detail {

inline QHash<QString, QString>& edidSerialCache()
{
    static QHash<QString, QString> s_cache;
    return s_cache;
}

inline QHash<QString, int>& edidMissCounter()
{
    static QHash<QString, int> s_counter;
    return s_counter;
}

/// Debug-build enforcement of the documented single-thread contract: the
/// function-local-static caches are mutated without synchronization, so every
/// public entry point must run on the application (GUI/main) thread. A null
/// instance (headless unit test before any QCoreApplication) is permitted.
inline void assertMainThread()
{
    Q_ASSERT(!QCoreApplication::instance() || QThread::currentThread() == QCoreApplication::instance()->thread());
}

} // namespace detail

/**
 * @brief Read the EDID header serial from sysfs for a DRM connector.
 *
 * Scans `/sys/class/drm/card*-<connectorName>/edid`, validates the EDID
 * magic header, and extracts the serial number from bytes 12-15
 * (little-endian uint32, decimal-formatted).
 *
 * Cached after the first successful read. After 3 consecutive misses
 * the empty result is cached permanently to avoid unbounded sysfs I/O
 * for virtual displays / embedded panels. Use @ref invalidateEdidCache
 * on hotplug.
 */
inline QString readEdidHeaderSerial(const QString& connectorName)
{
    detail::assertMainThread();
    auto& cache = detail::edidSerialCache();
    auto cacheIt = cache.constFind(connectorName);
    if (cacheIt != cache.constEnd()) {
        return *cacheIt;
    }

    QString result;

    QDir drmDir(QStringLiteral("/sys/class/drm"));
    if (drmDir.exists()) {
        const QStringList entries = drmDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString& entry : entries) {
            const qsizetype dashPos = entry.indexOf(QLatin1Char('-'));
            if (dashPos < 0) {
                continue;
            }
            if (QStringView(entry).mid(dashPos + 1) != connectorName) {
                continue;
            }
            QFile edidFile(drmDir.filePath(entry) + QStringLiteral("/edid"));
            if (!edidFile.open(QIODevice::ReadOnly)) {
                continue;
            }
            QByteArray header = edidFile.read(16);
            if (header.size() < 16) {
                continue;
            }
            const auto* data = reinterpret_cast<const uint8_t*>(header.constData());
            if (data[0] != 0x00 || data[1] != 0xFF || data[2] != 0xFF || data[3] != 0xFF || data[4] != 0xFF
                || data[5] != 0xFF || data[6] != 0xFF || data[7] != 0x00) {
                continue;
            }
            uint32_t serial = data[12] | (static_cast<uint32_t>(data[13]) << 8)
                | (static_cast<uint32_t>(data[14]) << 16) | (static_cast<uint32_t>(data[15]) << 24);
            if (serial != 0) {
                result = QString::number(serial);
                break;
            }
        }
    }

    if (!result.isEmpty()) {
        cache.insert(connectorName, result);
        detail::edidMissCounter().remove(connectorName);
    } else {
        constexpr int maxRetries = 3;
        int& misses = detail::edidMissCounter()[connectorName];
        ++misses;
        if (misses >= maxRetries) {
            cache.insert(connectorName, result);
        }
    }
    return result;
}

/**
 * @brief Drop cached EDID serial data. Call on hotplug; pass an empty
 *        string to drop everything.
 */
inline void invalidateEdidCache(const QString& connectorName = QString())
{
    detail::assertMainThread();
    if (connectorName.isEmpty()) {
        detail::edidSerialCache().clear();
        detail::edidMissCounter().clear();
    } else {
        detail::edidSerialCache().remove(connectorName);
        detail::edidMissCounter().remove(connectorName);
    }
}

/**
 * @brief Coerce a possibly-hex serial ("0x0001C1A3") to decimal ("115107").
 *
 * KWin on Wayland exposes the EDID header serial as hex via
 * `QScreen::serialNumber()`. Both daemon and compositor must produce
 * byte-identical IDs, so we normalize to decimal.
 */
inline QString normalizeHexSerial(const QString& serial)
{
    if (serial.size() >= 3 && serial.at(0) == QLatin1Char('0')
        && (serial.at(1) == QLatin1Char('x') || serial.at(1) == QLatin1Char('X'))) {
        uint32_t numericSerial = 0;
        bool ok = true;
        bool allHex = true;
        for (qsizetype i = 2; i < serial.size(); ++i) {
            const char16_t u = serial.at(i).unicode();
            uint32_t nibble = 0;
            if (u >= u'0' && u <= u'9') {
                nibble = static_cast<uint32_t>(u - u'0');
            } else if (u >= u'a' && u <= u'f') {
                nibble = static_cast<uint32_t>(10 + (u - u'a'));
            } else if (u >= u'A' && u <= u'F') {
                nibble = static_cast<uint32_t>(10 + (u - u'A'));
            } else {
                allHex = false;
                break;
            }
            if (numericSerial > (0xFFFFFFFFu >> 4)) {
                ok = false;
                break;
            }
            numericSerial = (numericSerial << 4) | nibble;
        }
        if (!allHex) {
            numericSerial = serial.toUInt(&ok, 16);
        }
        if (ok && numericSerial != 0) {
            char numBuf[16];
            const auto [end, ec] = std::to_chars(numBuf, numBuf + sizeof(numBuf), numericSerial);
            if (ec == std::errc{}) {
                return QString::fromLatin1(numBuf, static_cast<qsizetype>(end - numBuf));
            }
        }
    }
    return serial;
}

/**
 * @brief Assemble a base identifier from EDID-style fields.
 *
 * "manuf:model:serial" when serial is available, "manuf:model" when
 * only those are present, empty when no field is set (caller should
 * fall back to the connector name).
 */
inline QString buildBaseId(const QString& manufacturer, const QString& model, const QString& serial)
{
    const qsizetype mLen = manufacturer.size();
    const qsizetype modLen = model.size();
    const qsizetype sLen = serial.size();
    if (sLen > 0) {
        QString out;
        out.resizeForOverwrite(mLen + modLen + sLen + 2);
        QChar* dst = out.data();
        if (mLen > 0) {
            std::memcpy(dst, manufacturer.constData(), static_cast<std::size_t>(mLen) * sizeof(QChar));
            dst += mLen;
        }
        *dst++ = QLatin1Char(':');
        if (modLen > 0) {
            std::memcpy(dst, model.constData(), static_cast<std::size_t>(modLen) * sizeof(QChar));
            dst += modLen;
        }
        *dst++ = QLatin1Char(':');
        std::memcpy(dst, serial.constData(), static_cast<std::size_t>(sLen) * sizeof(QChar));
        return out;
    }
    if (mLen > 0 || modLen > 0) {
        QString out;
        out.resizeForOverwrite(mLen + modLen + 1);
        QChar* dst = out.data();
        if (mLen > 0) {
            std::memcpy(dst, manufacturer.constData(), static_cast<std::size_t>(mLen) * sizeof(QChar));
            dst += mLen;
        }
        *dst++ = QLatin1Char(':');
        if (modLen > 0) {
            std::memcpy(dst, model.constData(), static_cast<std::size_t>(modLen) * sizeof(QChar));
        }
        return out;
    }
    return QString();
}

/**
 * @brief Build a base ID from raw EDID fields, sysfs serial authoritative.
 *
 * The per-connector sysfs EDID header serial is read FIRST and only falls
 * back to `QScreen::serialNumber()` (via `normalizeHexSerial`) when sysfs
 * yields nothing. Both decode the same EDID header field (bytes 12-15), so a
 * correctly-paired monitor produces a byte-identical id either way — but the
 * sysfs read is keyed by the real DRM connector and therefore cannot be
 * mis-paired, whereas `QScreen::serialNumber()` can: KWin's Wayland QPA hands
 * two IDENTICAL-model panels (same manuf+model, distinct serials) each other's
 * serial, stamping the wrong serial onto each logical output. That swap flips
 * left/right for every cross-output neighbor decision (a window "moved left"
 * lands on the right monitor, the OSD arrow points the wrong way, the source
 * monitor's reflow targets the wrong screen). Anchoring identity on the
 * connector-keyed sysfs value aligns us with the kernel/KWin geometry pairing.
 *
 * Returns the connector name as a final fallback so the result is always a
 * non-empty stable string.
 */
inline QString buildScreenBaseId(const QString& manufacturer, const QString& model, const QString& serialNumber,
                                 const QString& connectorName)
{
    QString serial = readEdidHeaderSerial(connectorName);
    if (serial.isEmpty()) {
        serial = normalizeHexSerial(serialNumber);
    }
    QString baseId = buildBaseId(manufacturer, model, serial);
    return baseId.isEmpty() ? connectorName : baseId;
}

} // namespace ScreenId

} // namespace PhosphorIdentity
