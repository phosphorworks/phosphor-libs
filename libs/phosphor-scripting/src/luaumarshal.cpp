// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "luaumarshal.h"

#include <lua.h>

#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace PhosphorScripting {
namespace Marshal {

namespace {

constexpr qsizetype StackUtf8Capacity = 256;

// Copies a NUL-free ASCII QString shorter than StackUtf8Capacity bytes into
// buf and NUL-terminates it. Returns false when non-ASCII, embedded NUL, or
// length >= StackUtf8Capacity requires a heap QByteArray fallback.
bool copyAsciiCString(const QString& s, char (&buf)[StackUtf8Capacity]) noexcept
{
    const qsizetype len = s.size();
    if (len >= StackUtf8Capacity) {
        return false;
    }
    const QChar* chars = s.constData();
    for (qsizetype i = 0; i < len; ++i) {
        const char16_t u = chars[i].unicode();
        if (u == 0 || u >= 0x80u) {
            return false;
        }
        buf[i] = static_cast<char>(u);
    }
    buf[len] = '\0';
    return true;
}

int clampTableHint(qsizetype count) noexcept
{
    if (count <= 0) {
        return 0;
    }
    const qsizetype limit = static_cast<qsizetype>(std::numeric_limits<int>::max());
    return static_cast<int>(count < limit ? count : limit);
}

} // namespace

void pushString(lua_State* L, const QString& s)
{
    const qsizetype len = s.size();
    if (len <= StackUtf8Capacity) {
        char buf[StackUtf8Capacity];
        const QChar* chars = s.constData();
        bool ascii = true;
        for (qsizetype i = 0; i < len; ++i) {
            const char16_t u = chars[i].unicode();
            if (u >= 0x80u) {
                ascii = false;
                break;
            }
            buf[i] = static_cast<char>(u);
        }
        if (ascii) {
            lua_pushlstring(L, buf, static_cast<size_t>(len));
            return;
        }
    }
    const QByteArray utf8 = s.toUtf8();
    lua_pushlstring(L, utf8.constData(), static_cast<size_t>(utf8.size()));
}

void getField(lua_State* L, int tableIdx, const QString& key)
{
    char buf[StackUtf8Capacity];
    if (copyAsciiCString(key, buf)) {
        lua_getfield(L, tableIdx, buf);
        return;
    }
    const QByteArray utf8 = key.toUtf8();
    if (utf8.contains('\0')) {
        const int abs = tableIdx < 0 ? lua_gettop(L) + tableIdx + 1 : tableIdx;
        lua_pushlstring(L, utf8.constData(), static_cast<size_t>(utf8.size()));
        lua_gettable(L, abs);
        return;
    }
    lua_getfield(L, tableIdx, utf8.constData());
}

void setField(lua_State* L, int tableIdx, const QString& key)
{
    char buf[StackUtf8Capacity];
    if (copyAsciiCString(key, buf)) {
        lua_setfield(L, tableIdx, buf);
        return;
    }
    const QByteArray utf8 = key.toUtf8();
    if (utf8.contains('\0')) {
        const int abs = tableIdx < 0 ? lua_gettop(L) + tableIdx + 1 : tableIdx;
        lua_pushlstring(L, utf8.constData(), static_cast<size_t>(utf8.size()));
        lua_insert(L, -2);
        lua_settable(L, abs);
        return;
    }
    lua_setfield(L, tableIdx, utf8.constData());
}

void pushVariant(lua_State* L, const QVariant& v, int depth)
{
    if (depth > MaxDepth || !v.isValid() || v.isNull()) {
        lua_pushnil(L);
        return;
    }
    // Reserve stack for this level's pushes (table + key + value). Luau only
    // guarantees LUA_MINSTACK free slots on entry; a deep/wide nest marshalled
    // outside a protected call would otherwise risk an uncatchable overflow.
    if (!lua_checkstack(L, 4)) {
        lua_pushnil(L);
        return;
    }

    switch (v.typeId()) {
    case QMetaType::Bool:
        lua_pushboolean(L, *static_cast<const bool*>(v.constData()) ? 1 : 0);
        return;
    case QMetaType::Int:
        lua_pushinteger(L, *static_cast<const int*>(v.constData()));
        return;
    case QMetaType::Short:
    case QMetaType::UShort:
    case QMetaType::SChar:
    case QMetaType::UChar:
        // All fit in lua_Integer (32-bit int) without loss.
        lua_pushinteger(L, v.toInt());
        return;
    case QMetaType::Double:
        lua_pushnumber(L, *static_cast<const double*>(v.constData()));
        return;
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Long:
    case QMetaType::ULong:
    case QMetaType::Float:
        // UInt and the 64-bit widths can exceed lua_Integer's range; push as a
        // double (Lua numbers are doubles) to avoid truncation.
        lua_pushnumber(L, v.toDouble());
        return;
    case QMetaType::QString:
        pushString(L, *static_cast<const QString*>(v.constData()));
        return;
    case QMetaType::QByteArray: {
        // Bytes, not text: a buffer keeps every byte, where a string would
        // need valid UTF-8 to come back as the same QString.
        const auto& bytes = *static_cast<const QByteArray*>(v.constData());
        void* data = lua_newbuffer(L, static_cast<size_t>(bytes.size()));
        if (!bytes.isEmpty()) {
            std::memcpy(data, bytes.constData(), static_cast<size_t>(bytes.size()));
        }
        return;
    }
    case QMetaType::QStringList: {
        const auto& list = *static_cast<const QStringList*>(v.constData());
        lua_createtable(L, clampTableHint(list.size()), 0);
        for (qsizetype i = 0; i < list.size(); ++i) {
            pushString(L, list.at(i));
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return;
    }
    case QMetaType::QVariantList: {
        const auto& list = *static_cast<const QVariantList*>(v.constData());
        lua_createtable(L, clampTableHint(list.size()), 0);
        for (qsizetype i = 0; i < list.size(); ++i) {
            pushVariant(L, list.at(i), depth + 1);
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return;
    }
    case QMetaType::QVariantMap: {
        const auto& map = *static_cast<const QVariantMap*>(v.constData());
        lua_createtable(L, 0, clampTableHint(map.size()));
        for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
            pushVariant(L, it.value(), depth + 1);
            setField(L, -2, it.key());
        }
        return;
    }
    default:
        if (v.canConvert<double>()) {
            lua_pushnumber(L, v.toDouble());
        } else {
            lua_pushnil(L);
        }
        return;
    }
}

namespace {

// State shared by one toVariant() walk: active table pointers on the stack (to
// cut cycles without heap allocations) plus node and string-byte budgets.
struct Walk
{
    const void* path[MaxDepth + 1]{};
    int pathSize = 0;
    int nodes = 0;
    qsizetype bytes = 0;
    bool exhausted = false;

    bool containsPath(const void* table) const noexcept
    {
        for (int i = 0; i < pathSize; ++i) {
            if (path[i] == table) {
                return true;
            }
        }
        return false;
    }
};

// Counts @p len bytes of string copy; false once the walk is over MaxBytes.
bool admitBytes(Walk& walk, size_t len)
{
    walk.bytes += static_cast<qsizetype>(std::min(len, static_cast<size_t>(MaxBytes) + 1));
    if (walk.bytes > MaxBytes) {
        walk.exhausted = true;
    }
    return !walk.exhausted;
}

QVariant convert(lua_State* L, int idx, int depth, Walk& walk);

QVariant convertTable(lua_State* L, int abs, int depth, Walk& walk)
{
    if (depth > MaxDepth) {
        return QVariant();
    }
    // Reserve stack for the reads below (rawgeti / pushvalue / next). See
    // the pushVariant note: this runs outside any protected call.
    if (!lua_checkstack(L, 4)) {
        return QVariant();
    }
    // lua_objlen returns the array border as int; guard the (not normally
    // reachable) negative case so the loop bound is always sane.
    const int n = lua_objlen(L, abs);
    if (n < 0) {
        return QVariant();
    }
    if (n > 0) {
        QVariantList list;
        list.reserve(std::min(n, MaxNodes - walk.nodes));
        for (int i = 1; i <= n && !walk.exhausted; ++i) {
            lua_rawgeti(L, abs, i);
            list.append(convert(L, -1, depth + 1, walk));
            lua_pop(L, 1);
        }
        return list;
    }
    QVariantMap map;
    lua_pushnil(L);
    while (lua_next(L, abs) != 0) {
        if (walk.exhausted) {
            lua_pop(L, 2); // value + key: lua_next is abandoned, not finished
            break;
        }
        // value at -1, key at -2. Read LUA_TSTRING keys directly because
        // lua_tolstring does not mutate an existing string. Copy non-string
        // keys before coercing so lua_next stays valid.
        size_t klen = 0;
        const char* k = nullptr;
        bool poppedKeyCopy = false;
        if (lua_type(L, -2) == LUA_TSTRING) {
            k = lua_tolstring(L, -2, &klen);
        } else {
            lua_pushvalue(L, -2);
            k = lua_tolstring(L, -1, &klen);
            poppedKeyCopy = true;
        }
        // Distinguish a genuinely empty-string key (kept) from a key that
        // failed coercion to a string (k == nullptr).
        const bool haveKey = (k != nullptr) && admitBytes(walk, klen);
        const QString key = haveKey ? QString::fromUtf8(k, static_cast<qsizetype>(klen)) : QString();
        if (poppedKeyCopy) {
            lua_pop(L, 1); // key copy
        }
        if (haveKey) {
            map.insert(key, convert(L, -1, depth + 1, walk));
        }
        lua_pop(L, 1); // value, keep original key for lua_next
    }
    return map;
}

QVariant convert(lua_State* L, int idx, int depth, Walk& walk)
{
    if (walk.exhausted || ++walk.nodes > MaxNodes) {
        walk.exhausted = true;
        return QVariant();
    }

    // Absolute index so stack growth during table reads doesn't shift it.
    const int abs = idx < 0 ? lua_gettop(L) + idx + 1 : idx;

    switch (lua_type(L, abs)) {
    case LUA_TNIL:
    case LUA_TNONE:
        return QVariant();
    case LUA_TBOOLEAN:
        return QVariant(lua_toboolean(L, abs) != 0);
    case LUA_TNUMBER: {
        const double n = lua_tonumber(L, abs);
        // Present whole numbers as integers so round-trips stay clean. The
        // cutoff is 2^53, the largest magnitude at which a double represents
        // every integer exactly; beyond it, keep the value as a double.
        if (std::isfinite(n) && std::floor(n) == n && std::fabs(n) <= 9007199254740992.0) {
            return QVariant(static_cast<qlonglong>(n));
        }
        return QVariant(n);
    }
    case LUA_TSTRING: {
        size_t len = 0;
        const char* s = lua_tolstring(L, abs, &len);
        if (!admitBytes(walk, len)) {
            return QVariant();
        }
        return QVariant(QString::fromUtf8(s, static_cast<qsizetype>(len)));
    }
    case LUA_TBUFFER: {
        // Bytes, not text: every byte stays, as pushVariant() gives a
        // QByteArray to a script. The bytes count toward MaxBytes as a
        // string's do.
        size_t len = 0;
        const void* data = lua_tobuffer(L, abs, &len);
        if (!admitBytes(walk, len)) {
            return QVariant();
        }
        return QVariant(QByteArray(static_cast<const char*>(data), static_cast<qsizetype>(len)));
    }
    case LUA_TTABLE: {
        if (depth > MaxDepth || walk.pathSize > MaxDepth) {
            return QVariant();
        }
        const void* table = lua_topointer(L, abs);
        if (walk.containsPath(table)) {
            return QVariant(); // a table inside itself: cut the cycle here
        }
        walk.path[walk.pathSize++] = table;
        QVariant value = convertTable(L, abs, depth, walk);
        --walk.pathSize;
        return value;
    }
    default:
        return QVariant();
    }
}

} // namespace

QVariant toVariant(lua_State* L, int idx, int depth, bool* tooLarge)
{
    Walk walk;
    QVariant value = convert(L, idx, depth, walk);
    if (tooLarge) {
        *tooLarge = walk.exhausted;
    }
    return walk.exhausted ? QVariant() : value;
}

} // namespace Marshal
} // namespace PhosphorScripting
