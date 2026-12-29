// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

.pragma library

// Paths and file URLs, for SettingsPathField. The file dialogs of Qt speak in
// URLs, and a settings file holds paths.

// The path of a file URL, or an empty string for another URL. A path can have
// any of the characters that a URL encodes (%, #, ?, a space).
function toPath(url) {
    var text = url.toString();
    if (text.indexOf("file:///") !== 0)
        return "";
    try {
        return decodeURIComponent(text.substring(7));
    } catch (error) {
        // A name that is not UTF-8 has no text form.
        return "";
    }
}

// The file URL of an absolute path, or of a path that starts with "~". An
// empty string for any other text, which names no folder here.
function toUrl(path, homeUrl) {
    var home = homeUrl.toString();
    if (path === "~" || path.indexOf("~/") === 0)
        return home + encodePath(path.substring(1));
    return path.charAt(0) === "/" ? "file://" + encodePath(path) : "";
}

function encodePath(path) {
    return path.split("/").map(encodeURIComponent).join("/");
}

// The folder that holds a file. A path with no slash has none.
function parentOf(path) {
    var slash = path.lastIndexOf("/");
    return slash < 0 ? "" : path.substring(0, Math.max(slash, 1));
}
