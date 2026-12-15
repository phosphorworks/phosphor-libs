// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorShaders/ShaderParamPreamble.h>

#include <PhosphorShaders/CustomParamsKey.h>

#include <QRegularExpression>
#include <QStringView>

#include <array>
#include <charconv>
#include <cstdint>
#include <type_traits>

namespace PhosphorShaders {

namespace {

static_assert(CustomParams::kFlatSlotCount <= 32, "Scalar slot bitmask assumes <= 32 slots");
static_assert(CustomColors::kColorCount <= 16, "Color slot bitmask assumes <= 16 slots");
static_assert(kMaxImageSlots == 4, "Image accessor table assumes 4 slots");

QString imageAccessor(int slot)
{
    if (slot < 0 || slot >= kMaxImageSlots) {
        return {};
    }
    static const std::array<QString, kMaxImageSlots> kImageAccessors = {
        QStringLiteral("uTexture0"),
        QStringLiteral("uTexture1"),
        QStringLiteral("uTexture2"),
        QStringLiteral("uTexture3"),
    };
    return kImageAccessors[static_cast<std::size_t>(slot)];
}

void appendInt(QString& out, int value)
{
    char buf[16];
    const auto res = std::to_chars(buf, buf + sizeof(buf), value);
    out.append(QLatin1StringView(buf, static_cast<qsizetype>(res.ptr - buf)));
}

int versionDirectiveEndView(QStringView source)
{
    // The BOM is not a Unicode whitespace category, so trimming would leave
    // it in front of `#version` and the first line would never match. Skip it
    // here rather than asking every caller to strip it first.
    qsizetype searchFrom = (!source.isEmpty() && source.at(0) == QChar(0xFEFF)) ? 1 : 0;
    bool inBlockComment = false;
    static constexpr char16_t kVersionToken[8] = {u'#', u'v', u'e', u'r', u's', u'i', u'o', u'n'};

    while (searchFrom < source.size()) {
        const qsizetype lineEnd = source.indexOf(QLatin1Char('\n'), searchFrom);
        const qsizetype lineStop = lineEnd < 0 ? source.size() : lineEnd;
        QStringView line = source.sliced(searchFrom, lineStop - searchFrom);

        if (inBlockComment) {
            const qsizetype closeIdx = line.indexOf(u"*/");
            if (closeIdx < 0) {
                if (lineEnd < 0) {
                    break;
                }
                searchFrom = lineEnd + 1;
                continue;
            }
            line = line.sliced(closeIdx + 2);
            inBlockComment = false;
        }

        // Collect the first 8 non-comment characters after leading whitespace
        // on the stack. Keep scanning inline comments to the end of the line
        // so the loop detects unclosed block comments.
        char16_t prefix[8] = {};
        int prefixLen = 0;
        bool started = false;
        const qsizetype len = line.size();
        for (qsizetype i = 0; i < len;) {
            const QChar ch = line.at(i);
            if (ch == u'/' && i + 1 < len) {
                const QChar next = line.at(i + 1);
                if (next == u'/') {
                    break;
                }
                if (next == u'*') {
                    const qsizetype closeIdx = line.indexOf(u"*/", i + 2);
                    if (closeIdx < 0) {
                        inBlockComment = true;
                        break;
                    }
                    i = closeIdx + 2;
                    continue;
                }
            }
            if (!started) {
                if (ch.isSpace()) {
                    ++i;
                    continue;
                }
                started = true;
            }
            if (prefixLen < 8) {
                prefix[prefixLen++] = ch.unicode();
            }
            ++i;
        }

        if (prefixLen == 8) {
            bool matches = true;
            for (int k = 0; k < 8; ++k) {
                if (prefix[k] != kVersionToken[k]) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                // A directive line that leaves a block comment open would put
                // every splice after it inside that comment. Refuse it rather
                // than return an insertion point there.
                return inBlockComment ? -1 : static_cast<int>(lineStop);
            }
        }
        if (lineEnd < 0) {
            break;
        }
        searchFrom = lineEnd + 1;
    }
    return -1;
}

} // namespace

/// A parameter id must be a valid GLSL identifier *body* — the `p_` prefix
/// guarantees a valid leading character, so a leading digit in the id is fine,
/// but anything outside `[A-Za-z0-9_]` (or an empty id) would produce a broken
/// `#define` token and is rejected.
bool isValidParamId(const QString& id)
{
    if (id.isEmpty()) {
        return false;
    }
    for (const QChar c : id) {
        const char16_t u = c.unicode();
        const bool ok = (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z') || (u >= u'0' && u <= u'9') || u == u'_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

/// Ids the shared animation header already defines as `p_<id>`, which a pack must
/// not shadow. VALIDATOR LINT ONLY: buildParamPreamble below does NOT skip these,
/// and must not start to on its own. Its lane numbering has to stay byte-identical
/// to the upload numbering in each family's translate*Params, and those skip on
/// !isValidParamId alone, so skipping on one side desyncs every later lane, which
/// is worse than the compile error it would prevent. Closing it properly means
/// skipping in AnimationShaderRegistry::paramPreamble (before it calls
/// buildParamPreamble) and translateAnimationParams together. buildParamPreamble
/// itself serves every family, and only the animation header reserves these.
bool isReservedAnimationParamId(const QString& id)
{
    // Kept in step with the `#define p_...` lines in the packs'
    // animation/shared/animation_uniforms.glsl by hand: that header is data,
    // not a compiled input, so nothing can assert the pairing. A grep for
    // "^#define p_" across the packs' */shared directories enumerates it.
    return id == QLatin1String("reversed");
}

QString buildParamPreamble(const QList<PreambleParam>& params)
{
    if (params.isEmpty()) {
        return {};
    }

    // Assign slots in two passes using fixed bitmasks. Reserve every in-range
    // explicit slot first, then fill omitted slots in declaration order so
    // p_<id> lanes match registry uploads.
    uint32_t usedScalar = 0;
    uint16_t usedColor = 0;
    uint8_t usedImage = 0;
    for (const PreambleParam& p : params) {
        if (!isValidParamId(p.id) || p.explicitSlot < 0) {
            continue;
        }
        switch (p.pool) {
        case PreambleParam::Pool::Scalar:
            if (p.explicitSlot < CustomParams::kFlatSlotCount) {
                usedScalar |= (uint32_t{1} << static_cast<unsigned>(p.explicitSlot));
            }
            break;
        case PreambleParam::Pool::Color:
            if (p.explicitSlot < CustomColors::kColorCount) {
                usedColor |= static_cast<uint16_t>(uint32_t{1} << static_cast<unsigned>(p.explicitSlot));
            }
            break;
        case PreambleParam::Pool::Image:
            if (p.explicitSlot < kMaxImageSlots) {
                usedImage |= static_cast<uint8_t>(uint32_t{1} << static_cast<unsigned>(p.explicitSlot));
            }
            break;
        }
    }

    int scalarNext = 0;
    int colorNext = 0;
    int imageNext = 0;
    const auto nextFree = [](auto& mask, int& next, int limit) -> int {
        while (next < limit && ((mask >> static_cast<unsigned>(next)) & 1U) != 0U) {
            ++next;
        }
        if (next >= limit) {
            return limit;
        }
        const int slot = next;
        mask |= static_cast<std::remove_reference_t<decltype(mask)>>(uint32_t{1} << static_cast<unsigned>(slot));
        ++next;
        return slot;
    };

    QString out;
    out.reserve(128 + params.size() * 44);
    out.append(u"// ---- generated parameter accessors (do not edit) ----\n");
    for (const PreambleParam& p : params) {
        if (!isValidParamId(p.id)) {
            out.append(u"// p: skipped a parameter with an invalid identifier\n");
            continue;
        }

        QString accessor;
        switch (p.pool) {
        case PreambleParam::Pool::Scalar: {
            const int slot =
                p.explicitSlot >= 0 ? p.explicitSlot : nextFree(usedScalar, scalarNext, CustomParams::kFlatSlotCount);
            accessor = CustomParams::glslAccessor(slot);
            break;
        }
        case PreambleParam::Pool::Color: {
            const int slot =
                p.explicitSlot >= 0 ? p.explicitSlot : nextFree(usedColor, colorNext, CustomColors::kColorCount);
            accessor = CustomColors::glslAccessor(slot);
            break;
        }
        case PreambleParam::Pool::Image: {
            const int slot = p.explicitSlot >= 0 ? p.explicitSlot : nextFree(usedImage, imageNext, kMaxImageSlots);
            accessor = imageAccessor(slot);
            break;
        }
        }

        if (accessor.isEmpty()) {
            out.append(u"// p: skipped \"");
            out.append(p.id);
            out.append(u"\" (slot out of range)\n");
            continue;
        }
        out.append(u"#define p_");
        out.append(p.id);
        out.append(u' ');
        out.append(accessor);
        out.append(u'\n');
    }
    out.append(u"// -----------------------------------------------------\n");
    return out;
}

QString kwinDefineBlock(const QString& eol)
{
    return QStringLiteral("#ifndef GL_ES") + eol + QStringLiteral("#extension GL_ARB_explicit_attrib_location : enable")
        + eol + QStringLiteral("#extension GL_ARB_separate_shader_objects : enable") + eol + QStringLiteral("#endif")
        + eol + QStringLiteral("#define PHOSPHOR_KWIN") + eol;
}

QString stripVaryingLocations(const QString& source, ShaderStage stage)
{
    // The qualifier, then any interpolation or auxiliary qualifiers, then the
    // storage qualifier that makes the declaration a varying. The lookahead
    // keeps those qualifiers and the `in`/`out` in place, and may cross a
    // newline, since a qualifier on a line of its own is legal GLSL. The
    // whitespace the match itself consumes is blanks only, never \s, so a
    // match cannot swallow a newline and shift the line numbers a compile
    // error reports.
    static const QRegularExpression vertexOut(QStringLiteral(
        R"(\blayout[ \t]*\([ \t]*location[ \t]*=[ \t]*\d+[ \t]*\)[ \t]*(?=\s*(?:(?:flat|smooth|noperspective|centroid|sample|invariant|precise)\s+)*out\b))"));
    static const QRegularExpression fragmentIn(QStringLiteral(
        R"(\blayout[ \t]*\([ \t]*location[ \t]*=[ \t]*\d+[ \t]*\)[ \t]*(?=\s*(?:(?:flat|smooth|noperspective|centroid|sample|invariant|precise)\s+)*in\b))"));
    QString out = source;
    out.remove(stage == ShaderStage::Vertex ? vertexOut : fragmentIn);
    return out;
}

namespace {

/// KWin's own top-level rewrite: @p prologue, then @p source with every line
/// that starts with `#version` blanked. KWin tests the raw line with
/// startsWith, untrimmed, and splits on '\n' alone, so a CRLF source keeps its
/// '\r' on every line it passes through, and a blanked line keeps its newline.
QString kwinRewrite(const QString& prologue, const QString& source)
{
    QString out;
    out.reserve(prologue.size() + source.size());
    out.append(prologue);
    const QStringView view(source);
    qsizetype pos = 0;
    while (true) {
        const qsizetype nl = view.indexOf(QLatin1Char('\n'), pos);
        const QStringView line = nl < 0 ? view.sliced(pos) : view.sliced(pos, nl - pos);
        if (!line.startsWith(u"#version")) {
            out.append(line);
        }
        if (nl < 0) {
            break;
        }
        out.append(QLatin1Char('\n'));
        pos = nl + 1;
    }
    return out;
}

} // namespace

QString kwinGlesDialect(const QString& source)
{
    return kwinRewrite(QStringLiteral("#version 300 es\n"
                                      "#extension GL_OES_EGL_image_external : require\n"
                                      "precision highp float;\n"
                                      "precision highp sampler2D;\n"
                                      "precision highp sampler3D;\n"),
                       source);
}

QString kwinDesktopDialect(const QString& source)
{
    return kwinRewrite(QStringLiteral("#version 140\n"), source);
}

QString kwinTopDownTexcoordsDefine(const QString& eol)
{
    return QStringLiteral("#define PHOSPHOR_OFFSCREEN_TEXCOORDS_TOP_DOWN 1") + eol;
}

QString lineDirective(int line, int sourceString, const QString& eol)
{
    QString out;
    out.reserve(160 + eol.size() * 6);
    out.append(u"#if !defined(GL_ES) && __VERSION__ < 330");
    out.append(eol);
    out.append(u"#define PHOSPHOR_LINE_");
    appendInt(out, sourceString);
    out.append(u'_');
    appendInt(out, line);
    out.append(u' ');
    appendInt(out, line - 1);
    out.append(eol);
    out.append(u"#else");
    out.append(eol);
    out.append(u"#define PHOSPHOR_LINE_");
    appendInt(out, sourceString);
    out.append(u'_');
    appendInt(out, line);
    out.append(u' ');
    appendInt(out, line);
    out.append(eol);
    out.append(u"#endif");
    out.append(eol);
    out.append(u"#line PHOSPHOR_LINE_");
    appendInt(out, sourceString);
    out.append(u'_');
    appendInt(out, line);
    out.append(u' ');
    appendInt(out, sourceString);
    out.append(eol);
    return out;
}

QString kwinCompositorSource(const QString& source, ShaderStage stage, const QString& extraDefines,
                             bool* synthesizedVersion)
{
    QString working = source;
    if (working.startsWith(QChar(0xFEFF))) {
        working.remove(0, 1);
    }
    const QString eol = working.contains(QStringLiteral("\r\n")) ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QString extra = extraDefines;
    if (eol.size() == 2) {
        extra.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        extra.replace(QLatin1Char('\n'), eol);
    }
    const QString block = kwinDefineBlock(eol) + extra;
    const bool hasVersion = versionDirectiveEnd(working) >= 0;
    if (synthesizedVersion) {
        *synthesizedVersion = !hasVersion;
    }
    // A missing directive is synthesized rather than prepended around: GLSL
    // requires `#version` first, and the compositor's core and ES contexts
    // reject a source without one. The re-anchor keeps the author's first line
    // numbered 1, since the directive is not theirs.
    const QString finished = hasVersion
        ? spliceAfterVersion(working, block)
        : QStringLiteral("#version 450") + eol + block + lineDirective(1, 0, eol) + working;
    return stripVaryingLocations(finished, stage);
}

int versionDirectiveEnd(const QString& source)
{
    return versionDirectiveEndView(QStringView(source));
}

QString spliceAfterVersion(const QString& source, const QString& block)
{
    // Strip a leading BOM once, before the empty-block early return so the
    // result never carries one either way. This splice runs BEFORE the
    // compositor's kwinCompositorSource on the pointer, surface and animation
    // paths, and a preamble left in front of BOM+#version would make that step
    // see no directive and synthesize a second `#version`, which fails to
    // compile.
    const bool hasBom = !source.isEmpty() && source.at(0) == QChar(0xFEFF);
    const QStringView working = hasBom ? QStringView(source).sliced(1) : QStringView(source);
    if (block.isEmpty()) {
        return hasBom ? working.toString() : source;
    }
    // The newline and re-anchor emitted below follow the source's own
    // line-ending convention. The block is spliced as the caller built it.
    const QString eol = working.contains(u"\r\n") ? QStringLiteral("\r\n") : QStringLiteral("\n");

    const int versionEnd = versionDirectiveEndView(working);
    if (versionEnd < 0) {
        // No #version directive: prepend the block directly.
        QString out;
        out.reserve(block.size() + working.size());
        out.append(block);
        out.append(working);
        return out;
    }

    // 1-based line number of the #version line, so we can renumber the original
    // line that follows it (versionLineNo + 1) after inserting the block.
    const int versionLineNo = static_cast<int>(working.first(versionEnd).count(QLatin1Char('\n'))) + 1;

    // Insert just past the #version line's terminating newline; versionEnd IS
    // that newline unless the directive ends the file.
    const qsizetype insertPos = versionEnd < working.size() ? versionEnd + 1 : versionEnd;
    const QStringView prefix = working.first(insertPos);
    const QString directive = lineDirective(versionLineNo + 1, 0, eol);

    QString out;
    out.reserve(working.size() + block.size() + directive.size() + eol.size());
    out.append(prefix);
    if (!prefix.endsWith(QLatin1Char('\n'))) {
        out.append(eol);
    }
    out.append(block); // newline-terminated by buildParamPreamble
    out.append(directive);
    out.append(working.sliced(insertPos));
    return out;
}

} // namespace PhosphorShaders
