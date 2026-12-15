// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorScreens/ScreenIdentity.h"

#include "screenslogging.h"
#include "virtualidview.h"

#include <PhosphorIdentity/ScreenId.h>
#include <PhosphorIdentity/VirtualScreenId.h>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QStringView>
#include <QThread>

#include <algorithm>
#include <vector>

namespace PhosphorScreens::ScreenIdentity {

namespace {

/// Flat identifier cache entry. Held by pointer value (stable inside Qt's
/// QScreen lifetime) + name fingerprint (so stale entries can be swept
/// safely without dereferencing a possibly-dangling QScreen*).
struct IdentifierCacheEntry
{
    const QScreen* screen = nullptr;
    QString connectorName; ///< screen->name() at insert time
    QString baseId; ///< pre-disambiguation EDID base ID
    QString identifier; ///< full, disambiguation-aware screen ID
};

struct ReverseCacheEntry
{
    QString id;
    QPointer<QScreen> screen;
};

// Flat contiguous caches avoid QHash bucket overhead for small output counts.
// Reverse lookup compares QStringView keys directly with zero heap allocation.
std::vector<IdentifierCacheEntry>& identifierCache()
{
    static std::vector<IdentifierCacheEntry> s_cache;
    return s_cache;
}

std::vector<ReverseCacheEntry>& reverseCache()
{
    static std::vector<ReverseCacheEntry> s_cache;
    return s_cache;
}

using PhosphorScreens::Detail::physicalIdView;

void upsertReverseCache(QStringView key, QScreen* screen)
{
    auto& cache = reverseCache();
    for (auto& entry : cache) {
        if (entry.id == key) {
            entry.screen = screen;
            return;
        }
    }
    cache.push_back(ReverseCacheEntry{key.toString(), screen});
}

/// GUI-thread guard for the unsynchronized static caches. The header
/// documents the threading contract but nothing enforced it at runtime,
/// so a worker-thread misuse would silently corrupt the caches. In
/// debug builds this fires immediately at the misuse site; release
/// builds compile it out (matching the cache's lock-free posture).
#define PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD()                                                                         \
    Q_ASSERT_X(QCoreApplication::instance() != nullptr                                                                 \
                   && QThread::currentThread() == QCoreApplication::instance()->thread(),                              \
               Q_FUNC_INFO, "ScreenIdentity helpers must be called on the GUI thread")

/// The first connected screen in @p screens that @p matches accepts, or null.
/// A null entry in Qt's list is never handed to @p matches.
template<typename Predicate>
QScreen* firstMatchingScreen(const QList<QScreen*>& screens, Predicate matches)
{
    const auto found = std::find_if(screens.cbegin(), screens.cend(), [&matches](QScreen* screen) {
        return screen && matches(screen);
    });
    return found == screens.cend() ? nullptr : *found;
}

} // namespace

void reset()
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    // Full-cache wipe hook for tests and for hosts that tear down and
    // recreate QGuiApplication within one process. Distinct from
    // invalidateEdidCache(empty) only in intent: that one is the hotplug
    // path, this one is explicitly "start from nothing". Cascades through
    // PhosphorIdentity so the EDID-serial cache also resets.
    PhosphorIdentity::ScreenId::invalidateEdidCache(QString());
    identifierCache().clear();
    reverseCache().clear();
}

void invalidateComputedIdentifiers()
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    // Hotplug invalidation for the computed-identifier caches only.
    // Disambiguation (the "/CONNECTOR" suffix) is a function of the
    // full screen set — any add/remove can flip a screen's identifier
    // between bare and disambiguated forms even though that screen's
    // own EDID is unchanged. Leave the EDID serial cache alone; it's
    // keyed on connector and only invalidates on real monitor swap.
    identifierCache().clear();
    reverseCache().clear();
}

void invalidateEdidCache(const QString& connectorName)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    // Cascade through the cross-process EDID cache in PhosphorIdentity
    // first so subsequent identifier rebuilds see the fresh hardware
    // state.
    PhosphorIdentity::ScreenId::invalidateEdidCache(connectorName);

    if (connectorName.isEmpty()) {
        identifierCache().clear();
        reverseCache().clear();
        return;
    }

    // Sweep ALL entries whose cached connector matches — raw pointer keys
    // may be stale so we match by the stored connector name, not by
    // dereferencing the QScreen*. The connector name is captured at insert
    // time so a later `entry.screen->name()` would UB-deref a dangling pointer.
    auto& idCache = identifierCache();
    std::erase_if(idCache, [&connectorName](const IdentifierCacheEntry& entry) {
        return entry.connectorName == connectorName;
    });

    auto& byIdCache = reverseCache();
    std::erase_if(byIdCache, [&connectorName](const ReverseCacheEntry& entry) {
        return entry.screen.isNull() || entry.screen->name() == connectorName;
    });
}

QString baseIdentifierFor(const QScreen* screen)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    if (!screen) {
        return QString();
    }
    const auto& idCache = identifierCache();
    for (const auto& entry : idCache) {
        if (entry.screen == screen) {
            return entry.baseId;
        }
    }
    // Recompute from EDID fields. Cheap because the EDID-serial sysfs
    // read is cached one level down in PhosphorIdentity::ScreenId.
    return PhosphorIdentity::ScreenId::buildScreenBaseId(screen->manufacturer(), screen->model(),
                                                         screen->serialNumber(), screen->name());
}

QString identifierFor(const QScreen* screen)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    if (!screen) {
        return QString();
    }

    auto& cache = identifierCache();
    for (const auto& entry : cache) {
        if (entry.screen == screen) {
            return entry.identifier;
        }
    }

    const QString baseId = PhosphorIdentity::ScreenId::buildScreenBaseId(screen->manufacturer(), screen->model(),
                                                                         screen->serialNumber(), screen->name());
    QString result = baseId;

    // Disambiguate identical monitors via "/CONNECTOR" suffix.
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (const QScreen* other : screens) {
        if (other && other != screen && baseIdentifierFor(other) == baseId) {
            result = baseId + QLatin1Char('/') + screen->name();
            break;
        }
    }

    cache.push_back(IdentifierCacheEntry{screen, screen->name(), baseId, result});
    return result;
}

QString idForName(const QString& connectorName)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    if (connectorName.isEmpty()) {
        return connectorName;
    }
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (QScreen* screen : screens) {
        if (screen && screen->name() == connectorName) {
            return identifierFor(screen);
        }
    }
    return connectorName;
}

QString nameForId(const QString& screenId)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    if (screenId.isEmpty()) {
        return QString();
    }
    QScreen* screen = findByIdOrName(screenId);
    return screen ? screen->name() : QString();
}

QScreen* findByIdOrName(const QString& identifier)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    if (identifier.isEmpty()) {
        return QGuiApplication::primaryScreen();
    }

    // Virtual screen IDs ("EDID/vs:N") resolve to the physical parent via a
    // zero-allocation QStringView slice.
    const QStringView physView = physicalIdView(identifier);
    const QList<QScreen*> screens = QGuiApplication::screens();

    // Fast path: connector name match.
    if (QScreen* byConnector = firstMatchingScreen(screens, [physView](QScreen* screen) {
            return screen->name() == physView;
        })) {
        return byConnector;
    }

    auto& cache = reverseCache();
    for (size_t i = 0; i < cache.size(); ++i) {
        if (cache[i].id == physView) {
            QScreen* cached = cache[i].screen.data();
            if (cached && screens.contains(cached)) {
                return cached;
            }
            if (i + 1 < cache.size()) {
                cache[i] = std::move(cache.back());
            }
            cache.pop_back();
            break;
        }
    }

    // Next, a screen whose canonical identifier is physView itself. Never the
    // raw identifier: a virtual-screen id was reduced to its physical parent
    // above, and only that parent names a connected output.
    if (QScreen* exact = firstMatchingScreen(screens, [physView](QScreen* screen) {
            return identifierFor(screen) == physView;
        })) {
        upsertReverseCache(physView, exact);
        return exact;
    }

    // Disambiguated form: "Manuf:Model:Serial/CONNECTOR".
    // Operate on physView, which already has any "/vs:N" suffix stripped,
    // without allocating substrings.
    const qsizetype slashPos = physView.lastIndexOf(QLatin1Char('/'));
    if (slashPos > 0) {
        const QStringView connectorPart = physView.mid(slashPos + 1);
        const QStringView basePart = physView.left(slashPos);
        // The same monitor on the same connector first, then the base id alone.
        QScreen* disambiguated = firstMatchingScreen(screens, [connectorPart, basePart](QScreen* screen) {
            return screen->name() == connectorPart && baseIdentifierFor(screen) == basePart;
        });
        if (!disambiguated) {
            disambiguated = firstMatchingScreen(screens, [basePart](QScreen* screen) {
                return identifierFor(screen) == basePart;
            });
        }
        if (disambiguated) {
            upsertReverseCache(physView, disambiguated);
            return disambiguated;
        }
    }

    // Reverse fallback: stored config has bare base ID without suffix,
    // but currently-connected monitors are duplicates (so identifierFor
    // adds suffix). Match by base part of current screens.
    const bool bareEdidId = physView.contains(QLatin1Char(':')) && !physView.contains(QLatin1Char('/'));
    if (bareEdidId) {
        if (QScreen* byBase = firstMatchingScreen(screens, [physView](QScreen* screen) {
                return baseIdentifierFor(screen) == physView;
            })) {
            upsertReverseCache(physView, byBase);
            return byBase;
        }
    }

    return nullptr;
}

bool screensMatch(const QString& a, const QString& b)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    // Fast paths (string equal, one empty, either virtual) return BEFORE
    // any QScreen lookup so the VS-vs-physical case doesn't pay two walks
    // over QGuiApplication::screens() only to reject on the isVirtual
    // check at the end.
    if (a == b) {
        return true;
    }
    if (a.isEmpty() || b.isEmpty()) {
        return false;
    }
    if (PhosphorIdentity::VirtualScreenId::isVirtual(a) || PhosphorIdentity::VirtualScreenId::isVirtual(b)) {
        return false;
    }
    QScreen* sa = findByIdOrName(a);
    if (!sa) {
        return false;
    }
    QScreen* sb = findByIdOrName(b);
    return sb && sa == sb;
}

bool belongsToPhysicalScreen(const QString& storedScreenId, const QString& physicalScreenId)
{
    PS_SCREEN_IDENTITY_ASSERT_GUI_THREAD();
    if (storedScreenId.isEmpty() || physicalScreenId.isEmpty()) {
        return false;
    }
    if (PhosphorIdentity::VirtualScreenId::isVirtual(physicalScreenId)) {
        return false;
    }
    if (PhosphorIdentity::VirtualScreenId::isVirtual(storedScreenId)) {
        return screensMatch(PhosphorIdentity::VirtualScreenId::extractPhysicalId(storedScreenId), physicalScreenId);
    }
    return screensMatch(storedScreenId, physicalScreenId);
}

} // namespace PhosphorScreens::ScreenIdentity
