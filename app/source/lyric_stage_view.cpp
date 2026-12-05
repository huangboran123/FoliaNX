#include "folia/app/lyric_stage_view.hpp"
#include "folia/app/ui_theme.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace folia::app {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = kPi * 2.0f;

NVGcolor toNvg(const RgbColor& c, float a = 1.0f) {
    return nvgRGBAf(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f));
}

NVGcolor scaleAlpha(NVGcolor c, float mul) {
    return nvgRGBAf(c.r, c.g, c.b, std::clamp(c.a * mul, 0.0f, 1.0f));
}

NVGcolor withAlpha(NVGcolor c, float a) {
    return nvgRGBAf(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f));
}

NVGcolor mixNvg(NVGcolor a, NVGcolor b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return nvgRGBAf(
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t);
}

// Warm golden luminous highlight tuned like Folia's preview-fume / preview-lumi / preview-pat / preview-cad.
// In Daylight mode shifts to rich burnt honey-ochre so it keeps crisp editorial contrast on light alabaster.
NVGcolor foliaGold(const ThemePalette& pal, float a = 1.0f) {
    if (pal.isDaylight) {
        const auto ui = makeUiTokens(pal);
        const float r = 0.780f * 0.82f + ui.accent.r * 0.18f;
        const float g = 0.455f * 0.82f + ui.accent.g * 0.18f;
        const float b = 0.035f * 0.82f + ui.accent.b * 0.18f;
        return nvgRGBAf(std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), std::clamp(a, 0.0f, 1.0f));
    }
    const float r = 0.965f * 0.80f + pal.orbHighlight.r * 0.20f;
    const float g = 0.745f * 0.80f + pal.orbHighlight.g * 0.20f;
    const float b = 0.305f * 0.80f + pal.orbHighlight.b * 0.20f;
    return nvgRGBAf(std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), std::clamp(a, 0.0f, 1.0f));
}

// Vibrant sky-blue italic highlight matching Folia preview-tilt & preview-cappella.
// In Daylight mode deepens to crisp azure-cobalt for strong contrast against bright porcelain.
NVGcolor foliaSky(const ThemePalette& pal, float a = 1.0f) {
    if (pal.isDaylight) {
        const auto ui = makeUiTokens(pal);
        const float r = 0.105f * 0.72f + ui.accent.r * 0.28f;
        const float g = 0.395f * 0.72f + ui.accent.g * 0.28f;
        const float b = 0.855f * 0.72f + ui.accent.b * 0.28f;
        return nvgRGBAf(std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), std::clamp(a, 0.0f, 1.0f));
    }
    const float r = 0.36f * 0.72f + pal.accent.r * 0.28f;
    const float g = 0.68f * 0.72f + pal.accent.g * 0.28f;
    const float b = 0.96f * 0.72f + pal.accent.b * 0.28f;
    return nvgRGBAf(std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), std::clamp(a, 0.0f, 1.0f));
}

void setFontSafe(NVGcontext* vg, const char* preferred) {
    int id = nvgFindFont(vg, preferred);
    if (id >= 0) {
        nvgFontFaceId(vg, id);
        return;
    }
    int sans = nvgFindFont(vg, "sans");
    if (sans >= 0) {
        nvgFontFaceId(vg, sans);
        return;
    }
    nvgFontFace(vg, "regular");
}

std::string fmtTime(double sec) {
    int s = static_cast<int>(std::max(0.0, sec));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", s / 60, s % 60);
    return buf;
}

std::string fmtShortTime(double sec) {
    int s = static_cast<int>(std::max(0.0, sec));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
    return buf;
}

float seededRand(std::uint32_t seed, std::uint32_t salt) {
    std::uint32_t x = seed ^ (salt * 2654435761u);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return static_cast<float>(x & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

std::uint32_t hashString(const std::string& s) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

float easeOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

float smoothstep01(float edge0, float edge1, float x) {
    if (std::abs(edge1 - edge0) < 1e-6f) return (x >= edge1) ? 1.0f : 0.0f;
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float easeOutBack(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float c1 = 1.70158f;
    const float c3 = c1 + 1.0f;
    float u = t - 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
}

std::vector<std::string> splitUtf8Chars(const std::string& s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) step = s.size() - i;
        out.push_back(s.substr(i, step));
        i += step;
    }
    return out;
}

std::string truncateUtf8(const std::string& s, std::size_t maxChars) {
    auto chars = splitUtf8Chars(s);
    if (chars.size() <= maxChars) return s;
    std::string out;
    for (std::size_t i = 0; i < maxChars; ++i) out += chars[i];
    out += "…";
    return out;
}

bool isSpaceGlyph(const std::string& g) {
    return g.empty() || g == " " || g == "\t" || g == "\r" || g == "\n" || g == "\xE3\x80\x80";
}

struct TimedGlyph {
    std::string ch;
    double startSec = 0.0;
    double endSec = 0.0;
    float advance = 0.0f;
    bool isSpace = false;
};

double resolveLineEndSec(const LyricDocument& doc, int idx) {
    if (idx < 0 || idx >= static_cast<int>(doc.lines.size())) return 0.0;
    const auto& line = doc.lines[idx];
    if (line.endSec > line.startSec + 0.15) return line.endSec;
    if (idx + 1 < static_cast<int>(doc.lines.size()) && doc.lines[idx + 1].startSec > line.startSec + 0.15) {
        return std::min(line.startSec + 9.0, doc.lines[idx + 1].startSec);
    }
    return line.startSec + 4.0;
}

// Builds per-character timing + exact NanoVG advance width for ANY lyric line (word-timed OR line-LRC!)
std::vector<TimedGlyph> buildTimedGlyphs(
    NVGcontext* vg,
    const LyricDocument& doc,
    int lineIdx,
    float fontSize,
    const char* fontName) {
    std::vector<TimedGlyph> out;
    if (lineIdx < 0 || lineIdx >= static_cast<int>(doc.lines.size())) return out;
    const auto& line = doc.lines[lineIdx];
    const double lineEnd = resolveLineEndSec(doc, lineIdx);

    setFontSafe(vg, fontName);
    nvgFontSize(vg, fontSize);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

    auto measureAdv = [&](const std::string& g) -> float {
        if (g == " ") return fontSize * 0.30f;
        if (g == "\xE3\x80\x80") return fontSize * 0.65f;
        float adv = nvgTextBounds(vg, 0.0f, 0.0f, g.c_str(), nullptr, nullptr);
        return std::max(adv, fontSize * 0.25f);
    };

    if (line.hasWordTiming && !line.words.empty()) {
        for (const auto& w : line.words) {
            auto chars = splitUtf8Chars(w.text);
            if (chars.empty()) continue;
            const double wStart = w.startSec;
            const double wEnd = std::max(w.endSec, wStart + 0.08);
            int nonSpaceCount = 0;
            for (const auto& c : chars) {
                if (!isSpaceGlyph(c)) ++nonSpaceCount;
            }
            const double slot = (nonSpaceCount > 0) ? ((wEnd - wStart) / static_cast<double>(nonSpaceCount)) : 0.05;
            int nsIdx = 0;
            for (const auto& c : chars) {
                TimedGlyph tg;
                tg.ch = c;
                tg.isSpace = isSpaceGlyph(c);
                tg.advance = measureAdv(c);
                if (tg.isSpace) {
                    tg.startSec = wStart + nsIdx * slot;
                    tg.endSec = tg.startSec + 0.02;
                } else {
                    tg.startSec = wStart + nsIdx * slot;
                    tg.endSec = tg.startSec + std::max(slot, 0.06);
                    ++nsIdx;
                }
                out.push_back(std::move(tg));
            }
            if (w.endsWithSpace) {
                TimedGlyph sp;
                sp.ch = " ";
                sp.isSpace = true;
                sp.advance = fontSize * 0.28f;
                sp.startSec = wEnd;
                sp.endSec = wEnd;
                out.push_back(std::move(sp));
            }
        }
    } else {
        auto chars = splitUtf8Chars(line.text);
        int nonSpaceCount = 0;
        for (const auto& c : chars) {
            if (!isSpaceGlyph(c)) ++nonSpaceCount;
        }
        const double totalDur = std::max(0.45, (lineEnd - line.startSec) * 0.88);
        const double slot = (nonSpaceCount > 0) ? (totalDur / static_cast<double>(nonSpaceCount)) : 0.1;
        int nsIdx = 0;
        for (const auto& c : chars) {
            TimedGlyph tg;
            tg.ch = c;
            tg.isSpace = isSpaceGlyph(c);
            tg.advance = measureAdv(c);
            if (tg.isSpace) {
                tg.startSec = line.startSec + nsIdx * slot;
                tg.endSec = tg.startSec + 0.02;
            } else {
                tg.startSec = line.startSec + nsIdx * slot;
                tg.endSec = tg.startSec + std::max(slot, 0.08);
                ++nsIdx;
            }
            out.push_back(std::move(tg));
        }
    }
    return out;
}

// Multi-pass luminous glow glyph matching Folia's GlowWord / Fume / Lumiere / Partita / Cadenza bloom
void drawBloomingGlyph(
    NVGcontext* vg,
    float x,
    float y,
    const char* text,
    NVGcolor coreCol,
    NVGcolor glowCol,
    float glowStrength,
    float fontSize) {
    if (glowStrength > 0.02f) {
        // Radial luminous aura behind active character
        const float auraR = fontSize * (0.72f + glowStrength * 0.42f);
        NVGpaint aura = nvgRadialGradient(
            vg, x, y, fontSize * 0.06f, auraR,
            nvgRGBAf(glowCol.r, glowCol.g, glowCol.b, std::clamp(glowStrength * 0.34f, 0.0f, 0.46f)),
            nvgRGBAf(glowCol.r, glowCol.g, glowCol.b, 0.0f));
        nvgBeginPath(vg);
        nvgCircle(vg, x, y, auraR);
        nvgFillPaint(vg, aura);
        nvgFill(vg);

        // Wide + tight NanoVG font blur glow
        nvgFontBlur(vg, 13.0f * glowStrength);
        nvgFillColor(vg, nvgRGBAf(glowCol.r, glowCol.g, glowCol.b, std::clamp(glowStrength * 0.62f, 0.0f, 0.78f)));
        nvgText(vg, x, y, text, nullptr);

        nvgFontBlur(vg, 4.5f * glowStrength);
        nvgFillColor(vg, nvgRGBAf(glowCol.r, glowCol.g, glowCol.b, std::clamp(glowStrength * 0.75f, 0.0f, 0.88f)));
        nvgText(vg, x, y, text, nullptr);
        nvgFontBlur(vg, 0.0f);
    }

    nvgFillColor(vg, coreCol);
    nvgText(vg, x, y, text, nullptr);
}

// Pure NanoVG 12-vertex cross polygon (exact match to GeometricBackground.tsx getShapeClipPath('cross'))
void traceCrossPath(NVGcontext* vg, float size) {
    const float h = size * 0.5f;
    const float a = size * 0.16f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, -a, -h);
    nvgLineTo(vg,  a, -h);
    nvgLineTo(vg,  a, -a);
    nvgLineTo(vg,  h, -a);
    nvgLineTo(vg,  h,  a);
    nvgLineTo(vg,  a,  a);
    nvgLineTo(vg,  a,  h);
    nvgLineTo(vg, -a,  h);
    nvgLineTo(vg, -a,  a);
    nvgLineTo(vg, -h,  a);
    nvgLineTo(vg, -h, -a);
    nvgLineTo(vg, -a, -a);
    nvgClosePath(vg);
}

// Pure NanoVG 4-pointed diamond star (exact match to FumeBackground.ts 'spark')
void traceFumeSpark(NVGcontext* vg, float size) {
    const float outer = size * 0.5f;
    const float inner = size * 0.18f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, 0.0f, -outer);
    nvgLineTo(vg, inner, -inner);
    nvgLineTo(vg, outer, 0.0f);
    nvgLineTo(vg, inner, inner);
    nvgLineTo(vg, 0.0f, outer);
    nvgLineTo(vg, -inner, inner);
    nvgLineTo(vg, -outer, 0.0f);
    nvgLineTo(vg, -inner, -inner);
    nvgClosePath(vg);
}

// Pure NanoVG Pendolo clockwork primitives (1:1 port of pendoloClockworkDraw2d.ts)
void drawGearTeeth(
    NVGcontext* vg,
    float cx, float cy,
    float radius, int teethCount, float toothDepth,
    float rotationRad, NVGcolor strokeCol, float lineWidth,
    bool withFill, NVGcolor fillCol) {
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    nvgRotate(vg, rotationRad);

    const float innerR = radius - toothDepth;
    const float outerR = radius;
    const float anglePerTooth = kTwoPi / static_cast<float>(teethCount);

    nvgBeginPath(vg);
    for (int i = 0; i < teethCount; ++i) {
        const float baseAngle = static_cast<float>(i) * anglePerTooth;
        const float a0 = baseAngle - anglePerTooth * 0.22f;
        const float a1 = baseAngle - anglePerTooth * 0.12f;
        const float a2 = baseAngle + anglePerTooth * 0.12f;
        const float a3 = baseAngle + anglePerTooth * 0.22f;

        const float x0 = innerR * std::cos(a0), y0 = innerR * std::sin(a0);
        const float x1 = outerR * std::cos(a1), y1 = outerR * std::sin(a1);
        const float x2 = outerR * std::cos(a2), y2 = outerR * std::sin(a2);
        const float x3 = innerR * std::cos(a3), y3 = innerR * std::sin(a3);

        if (i == 0) nvgMoveTo(vg, x0, y0);
        else nvgLineTo(vg, x0, y0);
        nvgLineTo(vg, x1, y1);
        nvgLineTo(vg, x2, y2);
        nvgLineTo(vg, x3, y3);
    }
    nvgClosePath(vg);

    if (withFill) {
        nvgFillColor(vg, fillCol);
        nvgFill(vg);
    }
    nvgStrokeColor(vg, strokeCol);
    nvgStrokeWidth(vg, lineWidth);
    nvgStroke(vg);
    nvgRestore(vg);
}

void drawSpokedWheel(
    NVGcontext* vg,
    float cx, float cy,
    float hubR, float rimR, int spokeCount,
    float rotationRad, NVGcolor strokeCol, float lineWidth) {
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    nvgRotate(vg, rotationRad);
    nvgStrokeColor(vg, strokeCol);
    nvgStrokeWidth(vg, lineWidth);

    nvgBeginPath(vg);
    nvgCircle(vg, 0.0f, 0.0f, hubR);
    nvgStroke(vg);

    nvgBeginPath(vg);
    nvgCircle(vg, 0.0f, 0.0f, rimR);
    nvgStroke(vg);

    const float step = kTwoPi / static_cast<float>(spokeCount);
    for (int i = 0; i < spokeCount; ++i) {
        const float a = static_cast<float>(i) * step;
        nvgBeginPath(vg);
        nvgMoveTo(vg, hubR * std::cos(a), hubR * std::sin(a));
        nvgLineTo(vg, rimR * std::cos(a), rimR * std::sin(a));
        nvgStroke(vg);
    }

    // Weight-reduction circular windows along mid-radius
    const float midR = (hubR + rimR) * 0.5f;
    const float holeR = (rimR - hubR) * 0.22f;
    for (int i = 0; i < spokeCount; ++i) {
        const float a = static_cast<float>(i) * step + step * 0.5f;
        nvgBeginPath(vg);
        nvgCircle(vg, midR * std::cos(a), midR * std::sin(a), holeR);
        nvgStroke(vg);
    }
    nvgRestore(vg);
}

void drawHairspring(
    NVGcontext* vg,
    float cx, float cy,
    float startR, float endR, float coils,
    float oscillationRad, NVGcolor strokeCol, float lineWidth) {
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    nvgRotate(vg, oscillationRad);
    nvgStrokeColor(vg, strokeCol);
    nvgStrokeWidth(vg, lineWidth);

    const float totalAngle = coils * kTwoPi;
    const int steps = static_cast<int>(coils * 36.0f);
    nvgBeginPath(vg);
    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float angle = t * totalAngle;
        const float r = startR + (endR - startR) * std::pow(t, 0.9f);
        const float px = r * std::cos(angle);
        const float py = r * std::sin(angle);
        if (i == 0) nvgMoveTo(vg, px, py);
        else nvgLineTo(vg, px, py);
    }
    nvgStroke(vg);
    nvgRestore(vg);
}

void drawJewel(
    NVGcontext* vg,
    float cx, float cy,
    float outerR, float innerR,
    NVGcolor strokeOuter, NVGcolor strokeInner,
    float outerW, float innerW) {
    nvgBeginPath(vg);
    nvgCircle(vg, cx, cy, outerR);
    nvgStrokeColor(vg, strokeOuter);
    nvgStrokeWidth(vg, outerW);
    nvgStroke(vg);

    nvgBeginPath(vg);
    nvgCircle(vg, cx, cy, innerR);
    nvgStrokeColor(vg, strokeInner);
    nvgStrokeWidth(vg, innerW);
    nvgStroke(vg);
}

void drawBackArrow(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    const float hw = size * 0.44f;
    const float hh = size * 0.36f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx + hw, cy);
    nvgLineTo(vg, cx - hw, cy);
    nvgMoveTo(vg, cx - hw + hh, cy - hh);
    nvgLineTo(vg, cx - hw, cy);
    nvgLineTo(vg, cx - hw + hh, cy + hh);
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, 1.8f);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);
    nvgStroke(vg);
}

bool isHangulUtf8(const std::string& g) {
    if (g.size() != 3) return false;
    const unsigned char b0 = static_cast<unsigned char>(g[0]);
    const unsigned char b1 = static_cast<unsigned char>(g[1]);
    const unsigned char b2 = static_cast<unsigned char>(g[2]);
    if ((b0 & 0xF0) != 0xE0) return false;
    const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x0F) << 12)
                           | (static_cast<std::uint32_t>(b1 & 0x3F) << 6)
                           | static_cast<std::uint32_t>(b2 & 0x3F);
    return (cp >= 0xAC00u && cp <= 0xD7AFu)   // Hangul Syllables
        || (cp >= 0x1100u && cp <= 0x11FFu)   // Hangul Jamo
        || (cp >= 0x3130u && cp <= 0x318Fu);  // Hangul Compatibility Jamo
}

// Splits a timed glyph sequence cleanly into uneven poetic chunks (never splitting English or Korean words mid-word)
std::vector<std::vector<TimedGlyph>> splitGlyphsIntoChunks(
    const std::vector<TimedGlyph>& glyphs,
    int targetChunks,
    std::uint32_t seed) {
    std::vector<std::vector<TimedGlyph>> out;
    if (glyphs.empty()) return out;
    if (targetChunks <= 1 || glyphs.size() <= 3) {
        out.push_back(glyphs);
        return out;
    }

    // Group into atomic tokens:
    // - Consecutive ASCII alphanumeric letters stay together (English/Romaji words)
    // - Consecutive Korean Hangul syllables stay together with trailing space preserved (natural Korean word breaks)
    // - CJK ideographs/kana remain individually breakable while preserving any trailing space
    std::vector<std::vector<TimedGlyph>> tokens;
    for (std::size_t i = 0; i < glyphs.size(); ) {
        if (glyphs[i].isSpace) {
            ++i;
            continue;
        }
        unsigned char b0 = static_cast<unsigned char>(glyphs[i].ch[0]);
        if (b0 < 128 && std::isalnum(b0)) {
            std::vector<TimedGlyph> word;
            while (i < glyphs.size() && !glyphs[i].isSpace) {
                unsigned char bi = static_cast<unsigned char>(glyphs[i].ch[0]);
                if (bi >= 128) break;
                word.push_back(glyphs[i]);
                ++i;
            }
            if (i < glyphs.size() && glyphs[i].isSpace) {
                word.push_back(glyphs[i]);
                ++i;
            }
            tokens.push_back(std::move(word));
        } else if (isHangulUtf8(glyphs[i].ch)) {
            std::vector<TimedGlyph> word;
            while (i < glyphs.size() && !glyphs[i].isSpace && isHangulUtf8(glyphs[i].ch)) {
                word.push_back(glyphs[i]);
                ++i;
            }
            if (i < glyphs.size() && glyphs[i].isSpace) {
                word.push_back(glyphs[i]);
                ++i;
            }
            tokens.push_back(std::move(word));
        } else {
            std::vector<TimedGlyph> single;
            single.push_back(glyphs[i]);
            ++i;
            if (i < glyphs.size() && glyphs[i].isSpace) {
                single.push_back(glyphs[i]);
                ++i;
            }
            tokens.push_back(std::move(single));
        }
    }

    if (tokens.empty()) return out;
    int actualChunks = std::min<int>(targetChunks, static_cast<int>(tokens.size()));
    int remaining = static_cast<int>(tokens.size());
    int remChunks = actualChunks;
    int idx = 0;

    for (int c = 0; c < actualChunks; ++c) {
        int len = remaining;
        if (c < actualChunks - 1) {
            float avg = static_cast<float>(remaining) / static_cast<float>(remChunks);
            float r = seededRand(seed, static_cast<std::uint32_t>(c * 37 + 11));
            int raw = static_cast<int>(std::round(avg + (r - 0.5f) * avg * 0.9f));
            len = std::clamp(raw, 1, remaining - (remChunks - 1));
        }
        std::vector<TimedGlyph> chunk;
        for (int k = 0; k < len && idx < static_cast<int>(tokens.size()); ++k, ++idx) {
            for (const auto& tg : tokens[idx]) chunk.push_back(tg);
        }
        // Trim trailing space on chunk
        while (!chunk.empty() && chunk.back().isSpace) chunk.pop_back();
        if (!chunk.empty()) out.push_back(std::move(chunk));
        remaining -= len;
        --remChunks;
    }
    return out;
}

} // namespace

// ============================================================================
// Shared Folia Background Overlays (GeometricBackground + Sora Starfield)
// ============================================================================

void LyricStageRenderer::drawGeometricLayer(
    NVGcontext* vg,
    float w,
    float h,
    float timeSec,
    const ThemePalette& pal,
    unsigned int seed,
    bool subtle) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const float alphaMul = (subtle ? 0.55f : 1.0f) * (pal.isDaylight ? 0.72f : 1.0f);
    // Tint geometric silhouettes with cool teal/slate blended with cover palette (matches preview-lumi/pat/cad/tilt)
    const NVGcolor shapeCol = pal.isDaylight
        ? mixNvg(nvgRGBAf(0.28f, 0.40f, 0.58f, 1.0f), ui.accent, 0.35f)
        : mixNvg(nvgRGBAf(0.24f, 0.44f, 0.58f, 1.0f), toNvg(pal.orbHighlight, 1.0f), 0.35f);
    const NVGcolor accentCol = ui.accent;

    // 15 drifting audio-reactive geometric shapes (exact GeometricBackground.tsx count & mapping)
    for (int i = 0; i < 15; ++i) {
        const std::uint32_t s = seed + static_cast<std::uint32_t>(i * 97);
        const int shapeType = i % 4; // 0: circle, 1: square, 2: triangle, 3: cross
        const bool filled = (seededRand(s, 1) < 0.42f);
        const float baseX = seededRand(s, 2) * w;
        const float baseY = seededRand(s, 3) * h;
        const float size = 44.0f + seededRand(s, 4) * 98.0f;
        const float speed = 0.08f + seededRand(s, 5) * 0.14f;
        const float dir = (seededRand(s, 6) > 0.5f) ? 1.0f : -1.0f;
        const float initRot = seededRand(s, 7) * kTwoPi;
        const float baseOpacity = (0.10f + seededRand(s, 8) * 0.09f) * alphaMul;

        // Band reactivity per shape type (circle=bass, square=mid, triangle=mid, cross=treble)
        float band = smoothBass_;
        if (shapeType == 1 || shapeType == 2) band = smoothMid_;
        else if (shapeType == 3) band = smoothTreble_;
        const float scale = 0.94f + band * 0.34f;

        const float dx = std::sin(timeSec * speed + static_cast<float>(i) * 1.7f) * 34.0f * dir;
        const float dy = std::cos(timeSec * speed * 0.85f + static_cast<float>(i) * 2.3f) * 26.0f;
        const float rot = initRot + timeSec * speed * 0.55f * dir;

        nvgSave(vg);
        nvgTranslate(vg, baseX + dx, baseY + dy);
        nvgRotate(vg, rot);
        nvgScale(vg, scale, scale);

        const NVGcolor c = nvgRGBAf(shapeCol.r, shapeCol.g, shapeCol.b, baseOpacity);
        if (shapeType == 0) {
            nvgBeginPath(vg);
            nvgCircle(vg, 0.0f, 0.0f, size * 0.5f);
            if (filled) {
                nvgFillColor(vg, c);
                nvgFill(vg);
            } else {
                nvgStrokeColor(vg, nvgRGBAf(shapeCol.r, shapeCol.g, shapeCol.b, baseOpacity * 1.35f));
                nvgStrokeWidth(vg, 1.2f);
                nvgStroke(vg);
            }
        } else if (shapeType == 1) {
            nvgBeginPath(vg);
            nvgRect(vg, -size * 0.46f, -size * 0.46f, size * 0.92f, size * 0.92f);
            if (filled) {
                nvgFillColor(vg, c);
                nvgFill(vg);
            } else {
                nvgStrokeColor(vg, nvgRGBAf(shapeCol.r, shapeCol.g, shapeCol.b, baseOpacity * 1.25f));
                nvgStrokeWidth(vg, 1.15f);
                nvgStroke(vg);
            }
        } else if (shapeType == 2) {
            const float r = size * 0.52f;
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0.0f, -r);
            nvgLineTo(vg, -r * 0.88f, r * 0.72f);
            nvgLineTo(vg, r * 0.88f, r * 0.72f);
            nvgClosePath(vg);
            nvgFillColor(vg, c);
            nvgFill(vg);
        } else {
            traceCrossPath(vg, size * 0.78f);
            nvgFillColor(vg, c);
            nvgFill(vg);
        }
        nvgRestore(vg);
    }

    // 20 gently rising accent motes (matches GeometricBackground.tsx particles)
    for (int i = 0; i < 20; ++i) {
        const std::uint32_t s = seed + 4096u + static_cast<std::uint32_t>(i * 53);
        const float px = seededRand(s, 1) * w;
        const float speed = 10.0f + seededRand(s, 2) * 18.0f;
        const float phase = seededRand(s, 3) * h;
        const float py = h - std::fmod(phase + timeSec * speed, h + 40.0f) + 20.0f;
        const float r = 1.4f + seededRand(s, 4) * 2.4f;
        const float twinkle = 0.45f + 0.55f * std::sin(timeSec * (1.2f + seededRand(s, 5) * 2.0f) + static_cast<float>(i));
        const float op = (0.12f + seededRand(s, 6) * 0.22f) * twinkle * alphaMul;

        nvgBeginPath(vg);
        nvgCircle(vg, px + std::sin(timeSec * 0.6f + i) * 12.0f, py, r);
        nvgFillColor(vg, nvgRGBAf(accentCol.r, accentCol.g, accentCol.b, op));
        nvgFill(vg);
    }

    // Subtle Folia edge vignette preserving lyric legibility (never darkens Daylight mode)
    NVGpaint vig = pal.isDaylight
        ? nvgRadialGradient(
            vg, w * 0.5f, h * 0.5f, std::min(w, h) * 0.36f, std::max(w, h) * 0.82f,
            nvgRGBA(255, 255, 255, 0), nvgRGBA(218, 226, 240, subtle ? 30 : 48))
        : nvgRadialGradient(
            vg, w * 0.5f, h * 0.5f, std::min(w, h) * 0.34f, std::max(w, h) * 0.78f,
            nvgRGBA(0, 0, 0, 0), nvgRGBA(0, 0, 0, subtle ? 78 : 138));
    nvgBeginPath(vg);
    nvgRect(vg, -w * 0.14f, -h * 0.14f, w * 1.28f, h * 1.28f);
    nvgFillPaint(vg, vig);
    nvgFill(vg);
    nvgRestore(vg);
}

void LyricStageRenderer::drawStarfieldLayer(
    NVGcontext* vg,
    float w,
    float h,
    float timeSec,
    const ThemePalette& pal,
    float leftFadeX) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor dayMote = mixNvg(ui.accent, foliaGold(pal, 1.0f), 0.48f);
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t s = 918273u + static_cast<std::uint32_t>(i * 131);
        const float sx = seededRand(s, 1) * w;
        const float sy = seededRand(s, 2) * h;
        if (sx < leftFadeX) continue;
        const float edgeFade = std::clamp((sx - leftFadeX) / 140.0f, 0.0f, 1.0f);
        const float r = 0.8f + seededRand(s, 3) * 2.1f;
        const float twinkle = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(timeSec * (0.9f + seededRand(s, 4) * 2.4f) + static_cast<float>(i)));
        const float alpha = (0.28f + seededRand(s, 5) * 0.65f) * twinkle * edgeFade * (pal.isDaylight ? 0.52f : 1.0f);

        if (r > 2.0f) {
            NVGpaint glow = pal.isDaylight
                ? nvgRadialGradient(
                    vg, sx, sy, 0.5f, r * 3.8f,
                    nvgRGBAf(dayMote.r, dayMote.g, dayMote.b, alpha * 0.42f),
                    nvgRGBAf(dayMote.r, dayMote.g, dayMote.b, 0.0f))
                : nvgRadialGradient(
                    vg, sx, sy, 0.5f, r * 3.8f,
                    nvgRGBAf(0.85f, 0.92f, 1.0f, alpha * 0.45f),
                    nvgRGBAf(pal.accent.r, pal.accent.g, pal.accent.b, 0.0f));
            nvgBeginPath(vg);
            nvgCircle(vg, sx, sy, r * 3.8f);
            nvgFillPaint(vg, glow);
            nvgFill(vg);
        }
        nvgBeginPath(vg);
        nvgCircle(vg, sx, sy, r);
        nvgFillColor(vg, pal.isDaylight
            ? nvgRGBAf(dayMote.r, dayMote.g, dayMote.b, alpha)
            : nvgRGBAf(0.92f, 0.95f, 1.0f, alpha));
        nvgFill(vg);
    }
    nvgRestore(vg);
}

void LyricStageRenderer::drawStageSubtitle(
    NVGcontext* vg,
    float w,
    float h,
    const std::string& translation,
    const ThemePalette& pal) {
    if (translation.empty()) return;
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    setFontSafe(vg, "sans");
    nvgFontSize(vg, 18.0f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    const NVGcolor subCol = pal.isDaylight
        ? mixNvg(ui.textSecondary, foliaSky(pal, 0.92f), 0.30f)
        : mixNvg(foliaSky(pal, 0.88f), toNvg(pal.textSecondary, 0.88f), 0.35f);
    nvgFillColor(vg, subCol);
    nvgText(vg, w * 0.5f, h - 104.0f, truncateUtf8(translation, 46).c_str(), nullptr);
    nvgRestore(vg);
}

// ============================================================================
// Main Stage Entry Point
// ============================================================================

void LyricStageRenderer::onEnterStage() {
    lineEnterTimer_ = 0.0f;
    pendingLinePrime_ = true;
}

void LyricStageRenderer::draw(
    NVGcontext* vg,
    float width,
    float height,
    float dtSec,
    float timeSec,
    FoliaAppController& app,
    float chromeAlpha,
    float transitionMix,
    bool hideClassicCover) {
    const float p = std::clamp(transitionMix, 0.0f, 1.0f);
    if (p <= 0.002f) return;

    const auto pal = app.blendedPalette();
    const auto bands = app.playbackBands();
    const auto track = app.currentTrack();
    const auto doc = app.currentLyricsSnapshot();
    const double curSec = app.playbackPositionSec();
    const auto q = LyricParser::queryAt(doc, curSec, app.lyricOffsetMs());
    const float dt = std::clamp(dtSec, 0.001f, 0.05f);

    // Smooth audio band springs (Folia stiffness=300, damping=30 feel)
    const float bandLerp = 1.0f - std::exp(-dt * 14.0f);
    smoothBass_ += (bands.bass - smoothBass_) * bandLerp;
    smoothMid_ += (bands.mid - smoothMid_) * bandLerp;
    smoothTreble_ += (bands.treble - smoothTreble_) * bandLerp;
    smoothPower_ += (bands.peakPower - smoothPower_) * bandLerp;

    // Prime scroll spring on stage entry so lyrics glide gently into focus instead of jumping across rows
    if (pendingLinePrime_) {
        pendingLinePrime_ = false;
        const float targetIdx = (q.activeIndex >= 0) ? static_cast<float>(q.activeIndex) : 0.0f;
        if (std::abs(smoothLinePos_ - targetIdx) > 3.0f) {
            smoothLinePos_ = std::max(0.0f, targetIdx - 0.55f);
            smoothLineVel_ = 0.0f;
        }
    }

    // Track line entrance timer for crisp spring reveals on every line switch
    if (q.activeIndex != lastActiveLine_) {
        lastActiveLine_ = q.activeIndex;
        lineEnterTimer_ = 0.0f;
    } else {
        lineEnterTimer_ += dt;
    }

    // Critically damped spring toward active lyric line
    const float targetPos = (q.activeIndex >= 0) ? static_cast<float>(q.activeIndex) : 0.0f;
    const float acc = (targetPos - smoothLinePos_) * 78.0f - smoothLineVel_ * 16.5f;
    smoothLineVel_ += acc * dt;
    smoothLinePos_ += smoothLineVel_ * dt;

    // Pendolo horological motion (smooth escapement sweep + discrete 1-second stepping seconds gear)
    if (!app.isPlaybackPaused()) {
        pendoloEscapement_ += dt * (0.14f + smoothBass_ * 0.09f);
        const int curIntSec = static_cast<int>(std::floor(std::max(0.0, curSec)));
        if (curIntSec != pendoloLastSec_) {
            pendoloLastSec_ = curIntSec;
        }
        const float targetSecAngle = static_cast<float>(curIntSec) * (kTwoPi / 15.0f);
        pendoloSecondAngle_ += (targetSecAngle - pendoloSecondAngle_) * (1.0f - std::exp(-dt * 12.0f));
    }

    const unsigned int trackSeed = track ? hashString(track->id + track->title) : 0xF011Au;
    const VisualizerStyle style = app.visualizerStyle();

    // Staggered Home <-> Stage spatial choreography:
    // Stage body blooms forward (scale 0.93 -> 1.0, rise +24px -> 0) as Home parts cleanly.
    const float bodyAlpha = (p >= 0.996f) ? 1.0f : smoothstep01(0.16f, 0.96f, p);
    const float chromeMix = (p >= 0.996f) ? 1.0f : smoothstep01(0.30f, 1.0f, p);

    if (bodyAlpha > 0.004f) {
        const float stageScale = 0.93f + 0.07f * bodyAlpha;
        const float stageLiftY = (1.0f - bodyAlpha) * 24.0f;

        nvgSave(vg);
        stageLayerAlpha_ = bodyAlpha;
        if (bodyAlpha < 0.998f) {
            nvgGlobalAlpha(vg, bodyAlpha);
            nvgTranslate(vg, width * 0.5f, height * 0.48f + stageLiftY);
            nvgScale(vg, stageScale, stageScale);
            nvgTranslate(vg, -width * 0.5f, -height * 0.48f);
        }

        // Layer BackgroundStyle overlays (Latent geometric shapes / Sora starfield)
        const bool styleHasOwnGeo = (style == VisualizerStyle::Lumiere || style == VisualizerStyle::Partita ||
                                     style == VisualizerStyle::Cadenza || style == VisualizerStyle::Tilt ||
                                     style == VisualizerStyle::Cappella);
        if (app.backgroundStyle() == BackgroundStyle::Sora && style != VisualizerStyle::Pendolo) {
            drawStarfieldLayer(vg, width, height, timeSec, pal, 0.0f);
        } else if (app.backgroundStyle() == BackgroundStyle::Latent && !styleHasOwnGeo && style != VisualizerStyle::Fume && style != VisualizerStyle::Pendolo) {
            drawGeometricLayer(vg, width, height, timeSec, pal, trackSeed, true);
        }

        switch (style) {
            case VisualizerStyle::Classic:
                drawClassic(vg, width, height, doc, q, pal, bands, app.coverTextureHandle(), track, hideClassicCover);
                break;
            case VisualizerStyle::Fume:
                drawFume(vg, width, height, doc, q, curSec, pal, timeSec, track);
                break;
            case VisualizerStyle::Lumiere:
                drawGeometricLayer(vg, width, height, timeSec, pal, trackSeed, false);
                drawLumiere(vg, width, height, doc, q, curSec, pal, timeSec, track);
                break;
            case VisualizerStyle::Partita:
                drawGeometricLayer(vg, width, height, timeSec, pal, trackSeed, false);
                drawPartita(vg, width, height, doc, q, curSec, pal, timeSec, track);
                break;
            case VisualizerStyle::Cadenza:
                drawGeometricLayer(vg, width, height, timeSec, pal, trackSeed, false);
                drawCadenza(vg, width, height, doc, q, curSec, pal, timeSec, track);
                break;
            case VisualizerStyle::Pendolo:
                drawPendolo(vg, width, height, doc, q, curSec, pal, timeSec, app.coverTextureHandle(), track);
                break;
            case VisualizerStyle::Tilt:
                drawGeometricLayer(vg, width, height, timeSec, pal, trackSeed, false);
                drawTilt(vg, width, height, doc, q, curSec, pal, timeSec, track);
                break;
            case VisualizerStyle::Cappella:
                drawGeometricLayer(vg, width, height, timeSec, pal, trackSeed, false);
                drawCappella(vg, width, height, doc, q, curSec, pal, timeSec, app.coverTextureHandle(), track, app);
                break;
            case VisualizerStyle::Count:
                break;
        }

        nvgRestore(vg);
        stageLayerAlpha_ = 1.0f;
    }

    const float effChrome = chromeAlpha * chromeMix;

    // Top-left Folia back pill + top-right stage style switcher pill (slide gently down on enter)
    if (effChrome > 0.02f) {
        nvgSave(vg);
        if (chromeMix < 0.998f) {
            nvgTranslate(vg, 0.0f, -(1.0f - chromeMix) * 24.0f);
        }
        const auto ui = makeUiTokens(pal);

        if (ui.isDaylight) {
            NVGpaint bSh = nvgBoxGradient(vg, 28.0f, 27.0f, 120.0f, 38.0f, 19.0f, 14.0f,
                                          nvgRGBA(15, 23, 42, static_cast<int>(26 * effChrome)), nvgRGBA(15, 23, 42, 0));
            nvgBeginPath(vg);
            nvgRect(vg, 14.0f, 14.0f, 148.0f, 64.0f);
            nvgFillPaint(vg, bSh);
            nvgFill(vg);

            NVGpaint sSh = nvgBoxGradient(vg, width - 256.0f, 27.0f, 228.0f, 38.0f, 19.0f, 14.0f,
                                          nvgRGBA(15, 23, 42, static_cast<int>(26 * effChrome)), nvgRGBA(15, 23, 42, 0));
            nvgBeginPath(vg);
            nvgRect(vg, width - 270.0f, 14.0f, 256.0f, 64.0f);
            nvgFillPaint(vg, sSh);
            nvgFill(vg);
        }

        // Back button pill
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 28.0f, 24.0f, 120.0f, 38.0f, 19.0f);
        nvgFillColor(vg, scaleAlpha(ui.pillBg, effChrome));
        nvgFill(vg);
        nvgStrokeColor(vg, scaleAlpha(ui.borderStrong, effChrome));
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        drawBackArrow(vg, 49.0f, 43.0f, 12.0f, scaleAlpha(ui.textPrimary, effChrome));
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 15.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, scaleAlpha(ui.textPrimary, effChrome));
        nvgText(vg, 64.0f, 43.0f, "返回 [B]", nullptr);

        // Style pill top-right (tap or L/R cycles all 8 Folia styles!)
        const std::string styleText = std::string(visualizerStyleName(style)) + "  [L/R]";
        nvgBeginPath(vg);
        nvgRoundedRect(vg, width - 256.0f, 24.0f, 228.0f, 38.0f, 19.0f);
        nvgFillColor(vg, scaleAlpha(ui.pillBg, effChrome));
        nvgFill(vg);
        nvgStrokeColor(vg, withAlpha(ui.accent, 0.45f * effChrome));
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        nvgFontSize(vg, 14.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, withAlpha(ui.accent, 0.96f * effChrome));
        nvgText(vg, width - 142.0f, 43.0f, styleText.c_str(), nullptr);
        nvgRestore(vg);
    }

    // Live network / cache telemetry pill in Stage top-right (visible even when HUD fades on stall/error!)
    {
        const BgNetState ns = app.playbackNetState();
        const std::uint8_t bufPct = app.playbackBufferPercent();
        const std::uint16_t spd = app.playbackNetSpeedKBps();
        const std::uint8_t retry = app.playbackRetryCount();
        const bool urgent = (ns == BgNetState::ResolvingUrl || ns == BgNetState::Connecting ||
                             ns == BgNetState::Buffering || ns == BgNetState::Reconnecting ||
                             ns == BgNetState::RefreshingUrl || ns == BgNetState::NetError);
        const float pillAlpha = urgent ? std::max(effChrome, 0.88f * chromeMix) : effChrome;

        if (track && pillAlpha > 0.04f) {
            const auto ui = makeUiTokens(pal);
            std::string netTxt;
            NVGcolor dotCol = ui.accent;
            if (ns == BgNetState::CachedLocal) {
                netTxt = "缓存直播";
                dotCol = ui.isDaylight ? nvgRGB(22, 163, 74) : nvgRGB(74, 222, 128);
            } else if (ns == BgNetState::LocalFile) {
                netTxt = "本地无损直读";
                dotCol = ui.accent;
            } else if (ns == BgNetState::ResolvingUrl) {
                netTxt = "正在解析音源...";
                dotCol = nvgRGB(245, 180, 66);
            } else if (ns == BgNetState::Connecting) {
                netTxt = "正在连接服务器...";
                dotCol = nvgRGB(245, 180, 66);
            } else if (ns == BgNetState::Buffering) {
                char b[64];
                if (spd > 0) std::snprintf(b, sizeof(b), "网络缓冲 %u%% · %u KB/s", bufPct, spd);
                else if (bufPct > 0) std::snprintf(b, sizeof(b), "网络缓冲 %u%%", bufPct);
                else std::snprintf(b, sizeof(b), "网络缓冲中...");
                netTxt = b;
                dotCol = nvgRGB(245, 180, 66);
            } else if (ns == BgNetState::Reconnecting) {
                char b[64];
                if (retry > 0) std::snprintf(b, sizeof(b), "网络波动重连中 (%u/3)", retry);
                else std::snprintf(b, sizeof(b), "网络波动重连中...");
                netTxt = b;
                dotCol = nvgRGB(251, 146, 60);
            } else if (ns == BgNetState::RefreshingUrl) {
                netTxt = "直链已过期 · 刷新续播中";
                dotCol = nvgRGB(251, 146, 60);
            } else if (ns == BgNetState::NetError) {
                netTxt = "网络异常 · 按 A 重试";
                dotCol = nvgRGB(239, 68, 68);
            } else if (ns == BgNetState::Streaming) {
                if (spd > 0 && bufPct < 98) {
                    char b[64];
                    std::snprintf(b, sizeof(b), "在线缓冲 %u%% · %u KB/s", bufPct, spd);
                    netTxt = b;
                } else {
                    netTxt = "在线流畅播放";
                }
                dotCol = ui.accent;
            }

            if (!netTxt.empty()) {
                nvgSave(vg);
                if (chromeMix < 0.998f) {
                    nvgTranslate(vg, 0.0f, -(1.0f - chromeMix) * 24.0f);
                }
                setFontSafe(vg, "sans");
                nvgFontSize(vg, 13.0f);
                const float tw = nvgTextBounds(vg, 0.0f, 0.0f, netTxt.c_str(), nullptr, nullptr);
                const float pillW = tw + 34.0f;
                const float pillH = 34.0f;
                const float pillX = width - 268.0f - pillW;
                const float pillY = 26.0f;

                nvgBeginPath(vg);
                nvgRoundedRect(vg, pillX, pillY, pillW, pillH, pillH * 0.5f);
                nvgFillColor(vg, scaleAlpha(ui.pillBg, pillAlpha));
                nvgFill(vg);
                nvgStrokeColor(vg, nvgRGBAf(dotCol.r, dotCol.g, dotCol.b, 0.58f * pillAlpha));
                nvgStrokeWidth(vg, 1.1f);
                nvgStroke(vg);

                nvgBeginPath(vg);
                nvgCircle(vg, pillX + 14.0f, pillY + pillH * 0.5f, 4.0f);
                nvgFillColor(vg, withAlpha(dotCol, pillAlpha));
                nvgFill(vg);

                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                nvgFillColor(vg, ui.isDaylight ? withAlpha(dotCol, pillAlpha) : scaleAlpha(ui.textPrimary, pillAlpha));
                nvgText(vg, pillX + 24.0f, pillY + pillH * 0.5f, netTxt.c_str(), nullptr);
                nvgRestore(vg);
            }
        }
    }

    if (effChrome > 0.02f) {
        nvgSave(vg);
        if (chromeMix < 0.998f) {
            nvgTranslate(vg, 0.0f, (1.0f - chromeMix) * 30.0f);
        }
        drawBottomCapsule(vg, width, height, app, effChrome);
        nvgRestore(vg);
    }
}

// ============================================================================
// 1. Classic — Folia Classic Split Stage
// ============================================================================

void LyricStageRenderer::drawKaraokeLine(
    NVGcontext* vg,
    float x,
    float y,
    float fontSize,
    const char* fontName,
    int align,
    const LyricLine& line,
    const LyricQueryState& q,
    bool isActive,
    float opacity,
    const ThemePalette& pal) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    setFontSafe(vg, fontName);
    nvgFontSize(vg, fontSize);
    nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);

    float baseAlpha = isActive ? (line.hasWordTiming ? 0.36f : 0.98f) : opacity;
    nvgFillColor(vg, withAlpha(ui.textPrimary, baseAlpha));
    nvgText(vg, x, y, line.text.c_str(), nullptr);

    if (isActive && line.hasWordTiming && !line.words.empty()) {
        float bounds[4]{};
        nvgTextBounds(vg, x, y, line.text.c_str(), nullptr, bounds);
        float totalW = bounds[2] - bounds[0];
        float fillW = 0.0f;

        if (q.activeWordIndex >= 0) {
            std::string prefix;
            for (int i = 0; i < q.activeWordIndex && i < static_cast<int>(line.words.size()); ++i) {
                prefix += line.words[i].text;
            }
            float pBounds[4]{};
            if (!prefix.empty()) {
                nvgTextBounds(vg, 0.0f, 0.0f, prefix.c_str(), nullptr, pBounds);
                fillW = pBounds[2] - pBounds[0];
            }
            if (q.activeWordIndex < static_cast<int>(line.words.size())) {
                float wBounds[4]{};
                nvgTextBounds(vg, 0.0f, 0.0f, line.words[q.activeWordIndex].text.c_str(), nullptr, wBounds);
                fillW += (wBounds[2] - wBounds[0]) * q.activeWordProgress;
            }
        }
        fillW = std::clamp(fillW, 0.0f, totalW + 4.0f);

        nvgIntersectScissor(vg, bounds[0] - 4.0f, bounds[1] - 8.0f, fillW + 4.0f, (bounds[3] - bounds[1]) + 16.0f);
        nvgFontBlur(vg, 6.0f);
        nvgFillColor(vg, withAlpha(ui.accent, ui.isDaylight ? 0.34f : 0.45f));
        nvgText(vg, x, y, line.text.c_str(), nullptr);
        nvgFontBlur(vg, 0.0f);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 1.0f));
        nvgText(vg, x, y, line.text.c_str(), nullptr);
    }
    nvgRestore(vg);
}

void LyricStageRenderer::drawClassic(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    const ThemePalette& pal,
    const AudioBands& bands,
    int coverHandle,
    const std::optional<Track>& track,
    bool hideCover) {
    const auto ui = makeUiTokens(pal);
    const float artSize = std::min(300.0f, h * 0.42f);
    const float artX = 88.0f;
    const float artY = (h - artSize) * 0.44f;

    nvgSave(vg);
    if (!hideCover) {
        NVGpaint shadow = nvgBoxGradient(
            vg, artX, artY + 12.0f, artSize, artSize, 22.0f, 38.0f,
            ui.isDaylight ? nvgRGBA(15, 23, 42, 48) : nvgRGBA(0, 0, 0, 145),
            ui.isDaylight ? nvgRGBA(15, 23, 42, 0) : nvgRGBA(0, 0, 0, 0));
        nvgBeginPath(vg);
        nvgRect(vg, artX - 42.0f, artY - 24.0f, artSize + 84.0f, artSize + 90.0f);
        nvgFillPaint(vg, shadow);
        nvgFill(vg);

        nvgBeginPath(vg);
        nvgRoundedRect(vg, artX, artY, artSize, artSize, 20.0f);
        if (coverHandle > 0) {
            nvgFillPaint(vg, nvgImagePattern(vg, artX, artY, artSize, artSize, 0.0f, coverHandle, 1.0f));
        } else {
            nvgFillColor(vg, toNvg(pal.orbPrimary, ui.isDaylight ? 0.50f : 0.65f));
        }
        nvgFill(vg);
        nvgStrokeColor(vg, ui.isDaylight ? ui.borderStrong : nvgRGBA(255, 255, 255, 36));
        nvgStrokeWidth(vg, 1.2f);
        nvgStroke(vg);
    }

    if (track) {
        setFontSafe(vg, "sans");
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFontSize(vg, 26.0f);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, artX, artY + artSize + 24.0f, truncateUtf8(track->title, 18).c_str(), nullptr);

        nvgFontSize(vg, 18.0f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, artX, artY + artSize + 58.0f, truncateUtf8(track->artist, 22).c_str(), nullptr);
    }

    drawSpectrumRibbon(vg, artX, artY + artSize + 96.0f, artSize, 36.0f, bands, pal, 0.85f);
    nvgRestore(vg);

    const float lyricX = artX + artSize + 76.0f;
    const float centerY = h * 0.46f;
    const float lineStep = 84.0f;

    if (doc.lines.empty()) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 30.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, lyricX, centerY, doc.sourceLabel.empty() ? "纯音乐 · 静享旋律" : doc.sourceLabel.c_str(), nullptr);
        return;
    }

    nvgSave(vg);
    nvgIntersectScissor(vg, lyricX - 20.0f, 64.0f, w - lyricX - 24.0f, h - 168.0f);
    for (int i = 0; i < static_cast<int>(doc.lines.size()); ++i) {
        float rel = static_cast<float>(i) - smoothLinePos_;
        if (std::abs(rel) > 4.6f) continue;

        float y = centerY + rel * lineStep;
        bool isActive = (i == q.activeIndex);
        float dist = std::abs(rel);
        float scale = isActive ? 1.0f : std::max(0.76f, 0.92f - dist * 0.05f);
        float opacity = isActive ? 1.0f : std::clamp(0.54f - dist * 0.11f, 0.14f, 0.54f);
        float size = 38.0f * scale;

        drawKaraokeLine(vg, lyricX, y, size, "sans", NVG_ALIGN_LEFT, doc.lines[i], q, isActive, opacity, pal);

        if (!doc.lines[i].translation.empty()) {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 18.0f * scale);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textSecondary, isActive ? 0.86f : opacity * 0.78f));
            nvgText(vg, lyricX, y + 30.0f, doc.lines[i].translation.c_str(), nullptr);
        }
    }
    nvgRestore(vg);
}

// ============================================================================
// 2. Fume — 1:1 Port of folia-major preview-fume.png + FumeBackground.ts + fumeCanvasText.ts
// ============================================================================

void LyricStageRenderer::drawFume(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor creamCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.96f, 0.94f, 0.86f, 1.0f);

    // 1. Editorial atmosphere veil (warm sunlit fine-paper in Daylight, deep velvety navy in Night)
    NVGpaint vel = pal.isDaylight
        ? nvgRadialGradient(
            vg, w * 0.5f, h * 0.46f, 90.0f, w * 0.82f,
            nvgRGBA(255, 253, 248, 76), nvgRGBA(236, 240, 248, 138))
        : nvgRadialGradient(
            vg, w * 0.5f, h * 0.46f, 80.0f, w * 0.78f,
            nvgRGBA(8, 12, 24, 92), nvgRGBA(4, 7, 16, 178));
    nvgBeginPath(vg);
    nvgRect(vg, -w * 0.14f, -h * 0.14f, w * 1.28f, h * 1.28f);
    nvgFillPaint(vg, vel);
    nvgFill(vg);

    // 2. Architectural FumeBackground wireframes (4-point diamond stars, giant open arcs, fine diagonals)
    const float paraX = -fumeCamX_ * 0.14f;
    // Giant open arc ring across center-right
    nvgSave(vg);
    nvgTranslate(vg, w * 0.68f + paraX * 0.5f, h * 0.48f);
    nvgRotate(vg, timeSec * 0.025f);
    nvgBeginPath(vg);
    nvgArc(vg, 0.0f, 0.0f, h * 0.58f, -kPi * 0.75f, kPi * 0.55f, NVG_CW);
    nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, pal.isDaylight ? 0.30f : 0.24f));
    nvgStrokeWidth(vg, 1.1f);
    nvgStroke(vg);

    nvgBeginPath(vg);
    nvgArc(vg, 0.0f, 0.0f, h * 0.82f, -kPi * 0.35f, kPi * 0.28f, NVG_CW);
    nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, pal.isDaylight ? 0.18f : 0.14f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);
    nvgRestore(vg);

    // Architectural diamond stars (exact FumeBackground 'spark' shapes from preview-fume.png!)
    struct StarSpec { float xRatio; float yRatio; float size; float rot; float alpha; };
    static constexpr StarSpec kStars[3] = {
        {0.11f, 0.34f, 152.0f, -0.22f, 0.28f},
        {0.68f, 0.30f, 178.0f,  0.18f, 0.38f},
        {0.89f, 0.76f, 128.0f, -0.45f, 0.16f},
    };
    for (int i = 0; i < 3; ++i) {
        nvgSave(vg);
        const float sx = w * kStars[i].xRatio + paraX * (0.4f + i * 0.2f);
        const float sy = h * kStars[i].yRatio + std::sin(timeSec * 0.35f + i * 2.1f) * 8.0f;
        nvgTranslate(vg, sx, sy);
        nvgRotate(vg, kStars[i].rot + timeSec * (i == 1 ? 0.04f : -0.03f));
        const float sc = 1.0f + smoothBass_ * 0.09f;
        nvgScale(vg, sc, sc);
        traceFumeSpark(vg, kStars[i].size);
        nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, kStars[i].alpha));
        nvgStrokeWidth(vg, 1.15f);
        nvgStroke(vg);
        nvgRestore(vg);
    }

    // Fine diagonal editorial drafting line in lower-left
    nvgBeginPath(vg);
    nvgMoveTo(vg, w * 0.05f, h * 0.72f);
    nvgLineTo(vg, w * 0.39f, h * 0.69f);
    nvgLineTo(vg, w * 0.48f, h * 0.96f);
    nvgStrokeColor(vg, pal.isDaylight ? nvgRGBA(15, 23, 42, 34) : nvgRGBA(255, 255, 255, 22));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 52.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "FoliaNX · 浮名", creamCol, goldCol, 0.45f, 52.0f);
        nvgRestore(vg);
        return;
    }

    // 3. Layered faint background lyric article wall (depth columns like preview-fume.png!)
    setFontSafe(vg, "serif");
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    for (int offset = -3; offset <= 6; ++offset) {
        if (offset == 0) continue;
        const int idx = q.activeIndex + offset;
        if (idx < 0 || idx >= static_cast<int>(doc.lines.size())) continue;
        const auto& ln = doc.lines[idx];
        const bool isLeftCol = (offset < 0 || offset == 1 || offset == 5);
        const float colX = isLeftCol ? (w * 0.04f + paraX * 0.25f) : (w * 0.53f + paraX * 0.35f);
        const float rowY = (offset < 0)
            ? (h * 0.38f + static_cast<float>(offset) * 44.0f)
            : (h * 0.34f + static_cast<float>(offset) * 48.0f);
        const float fontSz = (offset == -1 || offset == 1 || offset == 2) ? 34.0f : 28.0f;
        const float alpha = (offset == 1 || offset == -1) ? 0.52f : (offset == 2 ? 0.34f : 0.10f);
        nvgFontSize(vg, fontSz);
        nvgFillColor(vg, pal.isDaylight
            ? nvgRGBAf(0.14f, 0.19f, 0.30f, alpha * 0.65f)
            : nvgRGBAf(0.88f, 0.90f, 0.95f, alpha));
        nvgText(vg, colX, rowY, ln.text.c_str(), nullptr);
    }

    // 4. Giant Hero Active Line with smooth horizontal camera tracking + golden print stamp!
    const float heroFontPx = 68.0f;
    auto glyphs = buildTimedGlyphs(vg, doc, q.activeIndex, heroFontPx, "serif");
    float totalW = 0.0f;
    for (const auto& g : glyphs) totalW += g.advance;

    // Locate printing frontier X inside line
    float frontierX = 0.0f;
    int frontierIdx = -1;
    float accumX = 0.0f;
    for (int i = 0; i < static_cast<int>(glyphs.size()); ++i) {
        if (curSec >= glyphs[i].startSec) {
            frontierIdx = i;
            const double dur = std::max(0.06, glyphs[i].endSec - glyphs[i].startSec);
            const float prog = static_cast<float>(std::clamp((curSec - glyphs[i].startSec) / dur, 0.0, 1.0));
            frontierX = accumX + glyphs[i].advance * prog;
        }
        accumX += glyphs[i].advance;
    }

    // Target camera offset: if line fits screen, center gracefully; if wide, track frontier smoothly!
    const float targetCamX = (totalW <= w * 0.84f)
        ? ((w - totalW) * 0.5f)
        : std::clamp(w * 0.54f - frontierX, w * 0.88f - totalW, w * 0.10f);
    fumeCamX_ += (targetCamX - fumeCamX_) * 0.14f;

    const float baseY = h * 0.47f + std::sin(timeSec * 0.5f) * 4.0f;

    // Draw signature Fume Golden Print Stamp behind the printing frontier glyph (preview-fume.png!)
    if (frontierIdx >= 0 && frontierIdx < static_cast<int>(glyphs.size()) && !glyphs[frontierIdx].isSpace) {
        float fx = fumeCamX_;
        for (int i = 0; i < frontierIdx; ++i) fx += glyphs[i].advance;
        const float stampW = std::max(glyphs[frontierIdx].advance * 1.12f, heroFontPx * 0.86f);
        const float stampH = heroFontPx * 0.88f;
        const double dur = std::max(0.08, glyphs[frontierIdx].endSec - glyphs[frontierIdx].startSec);
        const float prog = static_cast<float>(std::clamp((curSec - glyphs[frontierIdx].startSec) / dur, 0.0, 1.0));
        const float dropY = (1.0f - easeOutCubic(std::min(1.0f, prog * 2.5f))) * -18.0f;
        const float stampAlpha = (pal.isDaylight ? 0.30f : 0.72f) * (1.0f - prog * 0.25f);

        nvgBeginPath(vg);
        nvgRect(vg, fx - (stampW - glyphs[frontierIdx].advance) * 0.5f, baseY - stampH * 0.62f + dropY, stampW, stampH);
        nvgFillColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, stampAlpha));
        nvgFill(vg);
    }

    // Draw hero glyphs with left-to-right warm ivory/espresso -> glowing amber-gold transition
    setFontSafe(vg, "serif");
    nvgFontSize(vg, heroFontPx);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    float gx = fumeCamX_;
    for (int i = 0; i < static_cast<int>(glyphs.size()); ++i) {
        const auto& tg = glyphs[i];
        const float cx = gx + tg.advance * 0.5f;
        gx += tg.advance;
        if (tg.isSpace || cx < -80.0f || cx > w + 80.0f) continue;

        const double dur = std::max(0.08, tg.endSec - tg.startSec);
        const float prog = static_cast<float>(std::clamp((curSec - tg.startSec) / dur, 0.0, 1.0));
        const bool reached = (curSec >= tg.startSec);
        const float lineFrac = (glyphs.size() > 1) ? static_cast<float>(i) / static_cast<float>(glyphs.size() - 1) : 0.5f;

        if (!reached) {
            nvgFillColor(vg, pal.isDaylight
                ? nvgRGBAf(0.36f, 0.34f, 0.30f, 0.44f)
                : nvgRGBAf(goldCol.r * 0.82f, goldCol.g * 0.72f, goldCol.b * 0.45f, 0.58f));
            nvgText(vg, cx, baseY, tg.ch.c_str(), nullptr);
        } else {
            const float isActiveFactor = (i == frontierIdx) ? 1.0f : std::max(0.28f, 1.0f - static_cast<float>(std::abs(frontierIdx - i)) * 0.16f);
            const NVGcolor coreCol = mixNvg(creamCol, goldCol, std::clamp(lineFrac * 0.55f + (i == frontierIdx ? 0.45f : 0.0f), 0.0f, 1.0f));
            const float glowStr = ((i == frontierIdx) ? (0.85f + 0.15f * std::sin(prog * kPi)) : (0.38f * isActiveFactor)) * (pal.isDaylight ? 0.65f : 1.0f);
            drawBloomingGlyph(vg, cx, baseY, tg.ch.c_str(), coreCol, goldCol, glowStr, heroFontPx);
        }
    }

    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 3. Lumiere — 1:1 Port of folia-major preview-lumi.png (Organic Wave + Radiant Active Bloom)
// ============================================================================

void LyricStageRenderer::drawLumiere(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor ivoryCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.93f, 0.94f, 0.97f, 0.96f);
    const NVGcolor peakGold = pal.isDaylight ? nvgRGBAf(0.86f, 0.42f, 0.04f, 1.0f) : nvgRGBAf(1.0f, 0.88f, 0.45f, 1.0f);

    // Subtle tiny vector sun/sparkle icons drifting like preview-lumi.png
    const float sunX = w * 0.18f + std::sin(timeSec * 0.25f) * 16.0f;
    const float sunY = h * 0.23f + std::cos(timeSec * 0.30f) * 10.0f;
    nvgBeginPath(vg);
    nvgCircle(vg, sunX, sunY, 9.0f);
    nvgStrokeColor(vg, pal.isDaylight ? nvgRGBA(42, 78, 128, 86) : nvgRGBA(130, 175, 210, 48));
    nvgStrokeWidth(vg, 1.1f);
    nvgStroke(vg);
    for (int r = 0; r < 8; ++r) {
        const float a = static_cast<float>(r) * (kTwoPi / 8.0f) + timeSec * 0.12f;
        nvgBeginPath(vg);
        nvgMoveTo(vg, sunX + std::cos(a) * 13.0f, sunY + std::sin(a) * 13.0f);
        nvgLineTo(vg, sunX + std::cos(a) * 18.0f, sunY + std::sin(a) * 18.0f);
        nvgStroke(vg);
    }

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "FoliaNX · 流光", ivoryCol, goldCol, 0.55f, 48.0f);
        nvgRestore(vg);
        return;
    }

    // Measure & auto-fit font size so the full kinetic line sits dramatically across center screen
    float fontPx = 62.0f;
    auto glyphs = buildTimedGlyphs(vg, doc, q.activeIndex, fontPx, "serif");
    float totalW = 0.0f;
    for (const auto& g : glyphs) totalW += g.advance * 1.06f;
    if (totalW > w * 0.82f && totalW > 1.0f) {
        fontPx = std::max(34.0f, fontPx * (w * 0.82f / totalW));
        glyphs = buildTimedGlyphs(vg, doc, q.activeIndex, fontPx, "serif");
        totalW = 0.0f;
        for (const auto& g : glyphs) totalW += g.advance * 1.06f;
    }

    const std::uint32_t lineSeed = static_cast<std::uint32_t>(q.activeIndex * 193 + 17);
    const float startX = (w - totalW) * 0.5f;
    const float baseY = h * 0.46f + std::sin(timeSec * 0.9f) * 6.0f;
    const float lineTilt = (seededRand(lineSeed, 1) - 0.5f) * 0.06f; // Gentle organic slant like preview-lumi.png!

    setFontSafe(vg, "serif");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    float gx = startX;
    for (int i = 0; i < static_cast<int>(glyphs.size()); ++i) {
        const auto& tg = glyphs[i];
        const float adv = tg.advance * 1.06f;
        const float cx = gx + adv * 0.5f;
        gx += adv;
        if (tg.isSpace) continue;

        const double dur = std::max(0.10, tg.endSec - tg.startSec);
        const float elapsed = static_cast<float>(curSec - tg.startSec);
        const bool isWaiting = (elapsed < -0.06f);
        const bool isActive = (elapsed >= -0.06f && curSec <= tg.endSec + 0.12);
        const float reveal = easeOutCubic((elapsed + 0.06f) / 0.24f);
        if (isWaiting) continue; // Lumiere reveals characters organically as sung (preview-lumi.png!)

        const float relX = cx - w * 0.5f;
        const float waveY = std::sin(static_cast<float>(i) * 0.65f + timeSec * 1.6f) * 5.0f + relX * lineTilt;
        const float charRot = (seededRand(lineSeed, static_cast<std::uint32_t>(i * 13 + 5)) - 0.5f) * 0.12f
                            + std::sin(timeSec * 1.2f + static_cast<float>(i)) * 0.025f;

        float scale = 0.84f + 0.16f * easeOutBack(reveal);
        float glow = 0.0f;
        NVGcolor col = nvgRGBAf(ivoryCol.r, ivoryCol.g, ivoryCol.b, reveal * 0.96f);

        if (isActive) {
            const float prog = std::clamp(elapsed / static_cast<float>(dur), 0.0f, 1.0f);
            const float pulse = std::sin(prog * kPi);
            scale = 1.12f + pulse * 0.22f + smoothPower_ * 0.06f;
            glow = (0.78f + pulse * 0.35f) * (pal.isDaylight ? 0.62f : 1.0f);
            col = mixNvg(goldCol, peakGold, pulse * 0.45f);
        } else {
            // Soft cooling afterglow on just-passed glyphs
            const float after = static_cast<float>(curSec - tg.endSec);
            const float cool = std::clamp(1.0f - after / 0.45f, 0.0f, 1.0f);
            if (cool > 0.01f) {
                col = mixNvg(ivoryCol, goldCol, cool * 0.55f);
                glow = cool * (pal.isDaylight ? 0.26f : 0.40f);
            }
        }

        nvgSave(vg);
        nvgTranslate(vg, cx, baseY + waveY + (1.0f - reveal) * 16.0f);
        nvgRotate(vg, charRot);
        nvgScale(vg, scale, scale);
        nvgFontSize(vg, fontPx);
        drawBloomingGlyph(vg, 0.0f, 0.0f, tg.ch.c_str(), col, goldCol, glow, fontPx);
        nvgRestore(vg);
    }

    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 4. Partita — 1:1 Port of folia-major preview-pat.png + partitaLayout.ts + PartitaChunk.tsx
// ============================================================================

void LyricStageRenderer::drawPartita(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor ivoryCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.94f, 0.95f, 0.97f, 0.96f);
    const NVGcolor peakGold = pal.isDaylight ? nvgRGBAf(0.86f, 0.42f, 0.04f, 1.0f) : nvgRGBAf(1.0f, 0.86f, 0.40f, 1.0f);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "FoliaNX · 云阶", ivoryCol, goldCol, 0.45f, 48.0f);
        nvgRestore(vg);
        return;
    }

    const std::uint32_t lineSeed = static_cast<std::uint32_t>(q.activeIndex * 271 + 41);
    const float baseFontPx = 64.0f;
    auto allGlyphs = buildTimedGlyphs(vg, doc, q.activeIndex, baseFontPx, "serif");

    // Decide 2–4 uneven poetic chunks (matches partitaLayout.ts buildSequentialColumns)
    int targetChunks = 3;
    if (allGlyphs.size() <= 4) targetChunks = 2;
    else if (allGlyphs.size() >= 10) targetChunks = 4;
    auto chunks = splitGlyphsIntoChunks(allGlyphs, targetChunks, lineSeed);
    if (chunks.empty()) {
        nvgRestore(vg);
        return;
    }

    const int rowCount = static_cast<int>(chunks.size());
    const float rowSpacing = std::min(104.0f, (h * 0.58f) / static_cast<float>(std::max(1, rowCount)));
    const float floatY = std::sin(timeSec * 0.90f) * 10.0f; // lyricContainerFloat
    const float startY = h * 0.45f - static_cast<float>(rowCount - 1) * rowSpacing * 0.5f + floatY;

    setFontSafe(vg, "serif");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int r = 0; r < rowCount; ++r) {
        const auto& chunk = chunks[r];
        if (chunk.empty()) continue;

        const double chunkStart = chunk.front().startSec;
        const double chunkEnd = chunk.back().endSec + 0.10;
        const bool waiting = (curSec < chunkStart - 0.08);
        const bool active = (!waiting && curSec <= chunkEnd);
        if (waiting) continue;

        const float enterProg = easeOutCubic(static_cast<float>(curSec - (chunkStart - 0.08)) / 0.28f);
        const bool guideLeft = (r % 2 == 0);
        const float staggerMag = 34.0f + seededRand(lineSeed, static_cast<std::uint32_t>(r * 19 + 3)) * 56.0f;
        const float staggerX = guideLeft ? -staggerMag : staggerMag;
        const float slideX = (1.0f - enterProg) * (guideLeft ? -42.0f : 42.0f);
        const float rowScale = active ? 1.06f : (0.86f + seededRand(lineSeed, static_cast<std::uint32_t>(r * 29 + 7)) * 0.16f);

        // Compute chunk width at rowScale
        float chunkW = 0.0f;
        for (const auto& tg : chunk) chunkW += tg.advance * rowScale;
        const float rowCx = w * 0.5f + staggerX + slideX;
        const float rowCy = startY + static_cast<float>(r) * rowSpacing;
        const float rowLeft = rowCx - chunkW * 0.5f;
        const float rowRight = rowCx + chunkW * 0.5f;

        // Exact PartitaChunk.tsx architectural L-shaped crosshair guide line!
        const NVGcolor guideCol = active
            ? nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, 0.88f * enterProg)
            : (pal.isDaylight
                ? nvgRGBA(15, 23, 42, static_cast<int>(64.0f * enterProg))
                : nvgRGBA(255, 255, 255, static_cast<int>(58.0f * enterProg)));
        const float baseLineY = rowCy + baseFontPx * rowScale * 0.44f;
        const float tickX = guideLeft ? (rowLeft - 10.0f) : (rowRight + 10.0f);

        if (active) {
            // Subtle glow under active golden crosshair
            nvgBeginPath(vg);
            nvgMoveTo(vg, rowLeft - 18.0f, baseLineY);
            nvgLineTo(vg, rowRight + 18.0f, baseLineY);
            nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, 0.30f * enterProg));
            nvgStrokeWidth(vg, 4.0f);
            nvgStroke(vg);
        }

        // Horizontal rule extending +18px each side
        nvgBeginPath(vg);
        const float ruleSpan = (rowRight - rowLeft + 36.0f) * enterProg;
        if (guideLeft) {
            nvgMoveTo(vg, rowLeft - 18.0f, baseLineY);
            nvgLineTo(vg, rowLeft - 18.0f + ruleSpan, baseLineY);
        } else {
            nvgMoveTo(vg, rowRight + 18.0f, baseLineY);
            nvgLineTo(vg, rowRight + 18.0f - ruleSpan, baseLineY);
        }
        nvgStrokeColor(vg, guideCol);
        nvgStrokeWidth(vg, 1.15f);
        nvgStroke(vg);

        // 32px vertical crosshair tick at the anchor corner
        nvgBeginPath(vg);
        nvgMoveTo(vg, tickX, baseLineY + 10.0f);
        nvgLineTo(vg, tickX, baseLineY + 10.0f - 32.0f * enterProg);
        nvgStrokeColor(vg, guideCol);
        nvgStrokeWidth(vg, 1.15f);
        nvgStroke(vg);

        // Render each glyph in the chunk; active glyph scales up dramatically in golden bloom (preview-pat.png `落`!)
        float gx = rowLeft;
        for (int gi = 0; gi < static_cast<int>(chunk.size()); ++gi) {
            const auto& tg = chunk[gi];
            const float adv = tg.advance * rowScale;
            const float gcx = gx + adv * 0.5f;
            gx += adv;
            if (tg.isSpace) continue;

            const bool gWaiting = (curSec < tg.startSec - 0.05);
            const bool gActive = (!gWaiting && curSec <= tg.endSec + 0.12);
            if (gWaiting) continue;

            const float gReveal = easeOutCubic(static_cast<float>(curSec - (tg.startSec - 0.05)) / 0.22f);
            const float jitterY = (seededRand(lineSeed, static_cast<std::uint32_t>(r * 61 + gi * 7)) - 0.5f) * 8.0f;
            const float jitterRot = (seededRand(lineSeed, static_cast<std::uint32_t>(r * 73 + gi * 11)) - 0.5f) * 0.08f;

            float gScale = rowScale * (0.90f + 0.10f * easeOutBack(gReveal));
            float glow = 0.0f;
            NVGcolor col = nvgRGBAf(ivoryCol.r, ivoryCol.g, ivoryCol.b, gReveal * 0.96f);

            if (gActive) {
                const double dur = std::max(0.08, tg.endSec - tg.startSec);
                const float prog = static_cast<float>(std::clamp((curSec - tg.startSec) / dur, 0.0, 1.0));
                const float pulse = std::sin(prog * kPi);
                gScale = rowScale * (1.28f + pulse * 0.18f);
                glow = (0.85f + pulse * 0.28f) * (pal.isDaylight ? 0.62f : 1.0f);
                col = mixNvg(goldCol, peakGold, pulse * 0.4f);
            }

            nvgSave(vg);
            nvgTranslate(vg, gcx, rowCy + jitterY);
            nvgRotate(vg, jitterRot);
            nvgScale(vg, gScale, gScale);
            nvgFontSize(vg, baseFontPx);
            drawBloomingGlyph(vg, 0.0f, 0.0f, tg.ch.c_str(), col, goldCol, glow, baseFontPx);
            nvgRestore(vg);
        }
    }

    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 5. Cadenza — 1:1 Port of folia-major preview-cad.png + cadenzaPlacements.ts
// ============================================================================

void LyricStageRenderer::drawCadenza(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor ivoryCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.92f, 0.94f, 0.97f, 0.96f);
    const NVGcolor peakGold = pal.isDaylight ? nvgRGBAf(0.86f, 0.42f, 0.04f, 1.0f) : nvgRGBAf(1.0f, 0.90f, 0.52f, 1.0f);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "FoliaNX · 华彩", ivoryCol, goldCol, 0.45f, 48.0f);
        nvgRestore(vg);
        return;
    }

    const std::uint32_t lineSeed = static_cast<std::uint32_t>(q.activeIndex * 353 + 19);
    const float fontPx = 56.0f;
    auto allGlyphs = buildTimedGlyphs(vg, doc, q.activeIndex, fontPx, "serif");
    // Filter out spaces for constellation scatter
    std::vector<TimedGlyph> glyphs;
    for (auto& g : allGlyphs) {
        if (!g.isSpace) glyphs.push_back(std::move(g));
    }
    if (glyphs.empty()) {
        nvgRestore(vg);
        return;
    }

    // Hero index chosen near middle (matches cadenzaPlacements.ts buildEmphasisMap)
    const int n = static_cast<int>(glyphs.size());
    const int heroIdx = std::clamp(n / 2 + static_cast<int>((seededRand(lineSeed, 1) - 0.5f) * 2.0f), 0, n - 1);

    // Build deterministic 2-row scattered constellation positions with generous spacing
    const int cols = std::max(2, (n + 1) / 2);
    const float spanW = std::min(w * 0.68f, static_cast<float>(cols) * 112.0f);
    const float cellW = spanW / static_cast<float>(std::max(1, cols));
    const float baseLeft = (w - spanW) * 0.5f + cellW * 0.5f;
    const float centerY = h * 0.45f;

    setFontSafe(vg, "serif");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int i = 0; i < n; ++i) {
        const auto& tg = glyphs[i];
        const bool isWaiting = (curSec < tg.startSec - 0.05);
        if (isWaiting) continue;

        const bool isActive = (curSec <= tg.endSec + 0.14);
        const bool isHero = (i == heroIdx);
        const float reveal = easeOutCubic(static_cast<float>(curSec - (tg.startSec - 0.05)) / 0.25f);

        // Interleave top/bottom constellation rows with organic seeded scatter (preview-cad.png!)
        const int colIdx = i / 2;
        const int row = i % 2;
        const float jx = (seededRand(lineSeed, static_cast<std::uint32_t>(i * 17 + 2)) - 0.5f) * cellW * 0.62f;
        const float jy = (seededRand(lineSeed, static_cast<std::uint32_t>(i * 23 + 5)) - 0.5f) * 62.0f;
        const float floatX = std::sin(timeSec * 0.85f + static_cast<float>(i) * 1.4f) * 6.0f;
        const float floatY = std::cos(timeSec * 0.72f + static_cast<float>(i) * 1.9f) * 8.0f;

        const float px = baseLeft + static_cast<float>(colIdx) * cellW + jx + floatX;
        const float py = centerY + (row == 0 ? -52.0f : 56.0f) + jy + floatY;
        const float rot = (seededRand(lineSeed, static_cast<std::uint32_t>(i * 31 + 9)) - 0.5f) * 0.16f;

        float scale = (isHero ? 1.32f : 1.0f) * (0.85f + 0.15f * easeOutBack(reveal));
        float glow = 0.0f;
        NVGcolor col = nvgRGBAf(ivoryCol.r, ivoryCol.g, ivoryCol.b, reveal * 0.95f);

        if (isActive) {
            const double dur = std::max(0.08, tg.endSec - tg.startSec);
            const float prog = static_cast<float>(std::clamp((curSec - tg.startSec) / dur, 0.0, 1.0));
            const float pulse = std::sin(prog * kPi);
            scale *= (1.14f + pulse * 0.18f);
            glow = (0.85f + pulse * 0.30f) * (pal.isDaylight ? 0.62f : 1.0f);
            col = mixNvg(goldCol, peakGold, pulse * 0.35f);
        } else {
            const float after = static_cast<float>(curSec - tg.endSec);
            const float warm = std::clamp(1.0f - after / 1.2f, 0.0f, 1.0f);
            if (warm > 0.01f) {
                col = mixNvg(ivoryCol, goldCol, warm * 0.45f);
                glow = warm * (pal.isDaylight ? 0.22f : 0.30f);
            }
        }

        // Signature Cadenza thin golden orbital halo ring around active & hero glyphs (preview-cad.png!)
        if (isActive || isHero) {
            const float ringR = fontPx * scale * (isActive ? 0.86f : 0.78f);
            const float ringAlpha = isActive ? (0.48f + smoothBass_ * 0.25f) : (0.28f * reveal);
            nvgBeginPath(vg);
            nvgCircle(vg, px, py, ringR);
            nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, ringAlpha));
            nvgStrokeWidth(vg, isActive ? 1.35f : 1.0f);
            nvgStroke(vg);
        }

        nvgSave(vg);
        nvgTranslate(vg, px, py);
        nvgRotate(vg, rot);
        nvgScale(vg, scale, scale);
        nvgFontSize(vg, fontPx);
        drawBloomingGlyph(vg, 0.0f, 0.0f, tg.ch.c_str(), col, goldCol, glow, fontPx);
        nvgRestore(vg);
    }

    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 6. Pendolo — 1:1 Port of folia-major preview-pendolo.png + pendoloClockworkDraw2d.ts
// ============================================================================

void LyricStageRenderer::drawPendolo(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double /*curSec*/,
    const ThemePalette& pal,
    float timeSec,
    int coverHandle,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);

    // 1. Watchmaker backdrop (silvered alabaster drafting plate in Daylight, deep nocturnal cosmos in Night)
    nvgBeginPath(vg);
    nvgRect(vg, -w * 0.14f, -h * 0.14f, w * 1.28f, h * 1.28f);
    nvgFillColor(vg, pal.isDaylight ? nvgRGBA(246, 248, 253, 148) : nvgRGBA(4, 6, 12, 168));
    nvgFill(vg);
    drawStarfieldLayer(vg, w, h, timeSec, pal, w * 0.34f);

    // 2. Exact Pendolo clockwork anchors (pendoloClockworkScene.ts)
    const float centerX = w * 0.145f;
    const float centerY = h * 0.50f;
    const float baseRadius = h * 0.43f;
    const float lyricRingRadius = baseRadius * 1.18f;
    const float escAngle = pendoloEscapement_;
    const float bassOsc = std::sin(timeSec * 4.5f) * (0.28f + smoothBass_ * 0.85f);

    const float balanceCx = centerX + baseRadius * 0.20f;
    const float balanceCy = centerY - baseRadius * 0.75f;
    const float balanceR = baseRadius * 0.28f;
    const float transCx = centerX + baseRadius * 0.32f;
    const float transCy = centerY + baseRadius * 0.78f;
    const float transR = baseRadius * 0.34f;
    const float secondGearCx = centerX + baseRadius * 0.68f;
    const float secondGearCy = centerY + baseRadius * 0.76f;
    const float secondGearR = baseRadius * 0.16f;
    const float idlerCx = (transCx + secondGearCx) * 0.5f + baseRadius * 0.04f;
    const float idlerCy = (transCy + secondGearCy) * 0.5f - baseRadius * 0.02f;
    const float idlerR = baseRadius * 0.08f;
    const float orbitR = baseRadius * 0.52f;
    const float planetR = baseRadius * 0.16f;
    const float coverRadius = baseRadius * 0.88f;
    const float gradientR = baseRadius * 1.65f;
    const float focalAxisEndRadius = lyricRingRadius - std::max(14.0f, baseRadius * 0.025f);

    // Clockwork palette derived from cover colors (blued-steel & charcoal engraving on Daylight silver dial)
    const NVGcolor pPrim = ui.textPrimary;
    const NVGcolor pAcc = pal.isDaylight
        ? mixNvg(nvgRGBAf(0.14f, 0.36f, 0.74f, 1.0f), ui.accent, 0.45f)
        : mixNvg(nvgRGBAf(0.62f, 0.78f, 0.92f, 1.0f), toNvg(pal.accent, 1.0f), 0.45f);
    const float lineBoost = pal.isDaylight ? 1.18f : 1.0f;
    auto colA = [lineBoost](NVGcolor c, float a) {
        return nvgRGBAf(c.r, c.g, c.b, std::clamp(a * lineBoost, 0.0f, 1.0f));
    };

    // 2.0 Central atmospheric radial veil
    NVGpaint dialGlow = pal.isDaylight
        ? nvgRadialGradient(
            vg, centerX, centerY, 0.0f, gradientR,
            nvgRGBAf(pAcc.r, pAcc.g, pAcc.b, 0.12f),
            nvgRGBA(255, 255, 255, 0))
        : nvgRadialGradient(
            vg, centerX, centerY, 0.0f, gradientR,
            nvgRGBAf(pal.orbPrimary.r * 0.45f, pal.orbPrimary.g * 0.55f, pal.orbPrimary.b * 0.65f, 0.52f),
            nvgRGBA(0, 0, 0, 0));
    nvgBeginPath(vg);
    nvgCircle(vg, centerX, centerY, gradientR);
    nvgFillPaint(vg, dialGlow);
    nvgFill(vg);

    // 2.1 Circular Album Cover glowing inside the Watch Face!
    if (coverHandle > 0) {
        nvgSave(vg);
        nvgBeginPath(vg);
        nvgCircle(vg, centerX, centerY, coverRadius);
        nvgFillPaint(vg, nvgImagePattern(
            vg, centerX - coverRadius, centerY - coverRadius,
            coverRadius * 2.0f, coverRadius * 2.0f, 0.0f, coverHandle, pal.isDaylight ? 0.32f : 0.44f));
        nvgFill(vg);
        nvgRestore(vg);
    }

    // 2.2 Five concentric technical guide rings
    const float ringMults[5] = {0.30f, 0.60f, 0.85f, 1.15f, 1.40f};
    nvgStrokeColor(vg, colA(pPrim, 0.16f));
    nvgStrokeWidth(vg, 1.0f);
    for (float rm : ringMults) {
        nvgBeginPath(vg);
        nvgCircle(vg, centerX, centerY, baseRadius * rm);
        nvgStroke(vg);
    }

    // 2.3 60 Outer Technical Radial Ticks (every 6 deg)
    const float outerTickR = baseRadius * 1.15f;
    for (int i = 0; i < 60; ++i) {
        const float a = static_cast<float>(i) * (kTwoPi / 60.0f) + escAngle * 0.2f;
        const bool major = (i % 5 == 0);
        const float len = major ? 12.0f : 6.0f;
        nvgBeginPath(vg);
        nvgMoveTo(vg, centerX + outerTickR * std::cos(a), centerY + outerTickR * std::sin(a));
        nvgLineTo(vg, centerX + (outerTickR + len) * std::cos(a), centerY + (outerTickR + len) * std::sin(a));
        nvgStrokeColor(vg, major ? colA(pAcc, 0.40f) : colA(pPrim, 0.16f));
        nvgStrokeWidth(vg, major ? 1.5f : 1.0f);
        nvgStroke(vg);
    }

    // 2.4 Main 36-tooth Escapement Gear Wheel + 6-spoke wheel + bevel rings + 48-ray guilloche + 12 rivets
    drawGearTeeth(vg, centerX, centerY, baseRadius + 8.0f, 36, 10.0f, escAngle, colA(pAcc, 0.58f), 2.0f, true, colA(pAcc, 0.08f));
    drawSpokedWheel(vg, centerX, centerY, baseRadius * 0.20f, baseRadius * 0.85f, 6, escAngle, colA(pPrim, 0.40f), 1.6f);

    nvgStrokeColor(vg, colA(pPrim, 0.20f));
    nvgStrokeWidth(vg, 0.9f);
    nvgBeginPath(vg); nvgCircle(vg, centerX, centerY, baseRadius * 0.88f); nvgStroke(vg);
    nvgBeginPath(vg); nvgCircle(vg, centerX, centerY, baseRadius * 0.92f); nvgStroke(vg);

    // 48-ray guilloche engraving
    const float gIn = baseRadius * 0.62f;
    const float gOut = baseRadius * 0.83f;
    for (int i = 0; i < 48; ++i) {
        const float a = static_cast<float>(i) * (kTwoPi / 48.0f) + escAngle;
        const float r0 = (i % 2 == 0) ? gIn : (gIn + (gOut - gIn) * 0.3f);
        nvgBeginPath(vg);
        nvgMoveTo(vg, centerX + r0 * std::cos(a), centerY + r0 * std::sin(a));
        nvgLineTo(vg, centerX + gOut * std::cos(a), centerY + gOut * std::sin(a));
        nvgStrokeColor(vg, colA(pPrim, i % 2 == 0 ? 0.12f : 0.07f));
        nvgStrokeWidth(vg, 0.8f);
        nvgStroke(vg);
    }

    // 12 outer rim rivets
    const float rivetR = baseRadius * 0.96f;
    nvgStrokeColor(vg, colA(pPrim, 0.28f));
    nvgStrokeWidth(vg, 0.9f);
    for (int i = 0; i < 12; ++i) {
        const float a = static_cast<float>(i) * (kTwoPi / 12.0f) + escAngle;
        nvgBeginPath(vg);
        nvgCircle(vg, centerX + rivetR * std::cos(a), centerY + rivetR * std::sin(a), 2.3f);
        nvgStroke(vg);
    }

    // 2.5 Center Sun Pinion (12 teeth) + Jewel Bearing
    drawGearTeeth(vg, centerX, centerY, baseRadius * 0.22f, 12, 6.0f, -escAngle * 2.5f, colA(pAcc, 0.72f), 1.9f, false, colA(pAcc, 0.0f));
    drawJewel(vg, centerX, centerY, 4.5f, 2.4f, colA(pAcc, 0.68f), colA(pAcc, 0.30f), 1.2f, 0.8f);

    // 2.6 Three Orbiting Planetary Gears (14 teeth)
    const float orbitBase = escAngle * 0.4f;
    for (int p = 0; p < 3; ++p) {
        const float pa = orbitBase + static_cast<float>(p) * (kTwoPi / 3.0f);
        const float px = centerX + orbitR * std::cos(pa);
        const float py = centerY + orbitR * std::sin(pa);
        drawGearTeeth(vg, px, py, planetR, 14, 5.0f, -escAngle * 3.0f + p * 0.5f, colA(pPrim, 0.28f), 1.5f, false, colA(pPrim, 0.0f));
        drawJewel(vg, px, py, 3.5f, 1.8f, colA(pAcc, 0.62f), colA(pAcc, 0.28f), 1.0f, 0.7f);
    }

    // 2.7 Upper Balance Wheel (20 teeth) + 3.5-coil Bass-Oscillating Hairspring (游丝)
    const float balAngle = timeSec * 0.12f;
    drawGearTeeth(vg, balanceCx, balanceCy, balanceR, 20, 7.0f, balAngle, colA(pAcc, 0.72f), 1.9f, true, colA(pAcc, 0.10f));
    nvgBeginPath(vg);
    nvgCircle(vg, balanceCx, balanceCy, balanceR * 0.52f);
    nvgStrokeColor(vg, colA(pPrim, 0.32f));
    nvgStrokeWidth(vg, 1.6f);
    nvgStroke(vg);
    drawHairspring(vg, balanceCx, balanceCy, balanceR * 0.56f, balanceR * 0.88f, 3.5f, bassOsc * 0.6f + balAngle * 0.3f, colA(pAcc, 0.36f), 0.9f);
    drawJewel(vg, balanceCx, balanceCy, 3.5f, 1.8f, colA(pAcc, 0.65f), colA(pAcc, 0.28f), 1.0f, 0.7f);

    // 2.8 Lower Meshing Transmission Gear (24 teeth) + 5 spokes + Geneva stripes
    const float transAngle = -escAngle * 1.4f;
    drawGearTeeth(vg, transCx, transCy, transR, 24, 7.0f, transAngle, colA(pPrim, 0.44f), 1.7f, false, colA(pPrim, 0.0f));
    drawSpokedWheel(vg, transCx, transCy, transR * 0.25f, transR * 0.85f, 5, transAngle, colA(pPrim, 0.32f), 1.4f);
    drawJewel(vg, transCx, transCy, 3.5f, 1.8f, colA(pAcc, 0.65f), colA(pAcc, 0.28f), 1.0f, 0.7f);

    // 2.9 Seconds Gear (15 teeth ticking each second!) + Idler Pinion (10 teeth)
    drawGearTeeth(vg, secondGearCx, secondGearCy, secondGearR, 15, 5.0f, pendoloSecondAngle_, colA(pAcc, 0.60f), 1.6f, true, colA(pAcc, 0.06f));
    drawSpokedWheel(vg, secondGearCx, secondGearCy, secondGearR * 0.28f, secondGearR * 0.76f, 4, -pendoloSecondAngle_, colA(pPrim, 0.30f), 1.2f);
    drawJewel(vg, secondGearCx, secondGearCy, 2.8f, 1.5f, colA(pAcc, 0.60f), colA(pAcc, 0.28f), 0.9f, 0.6f);

    drawGearTeeth(vg, idlerCx, idlerCy, idlerR, 10, 3.5f, escAngle * 2.2f, colA(pPrim, 0.30f), 1.2f, false, colA(pPrim, 0.0f));
    drawJewel(vg, idlerCx, idlerCy, 2.2f, 1.2f, colA(pAcc, 0.60f), colA(pAcc, 0.28f), 0.8f, 0.5f);

    // 2.10 Focal Axis Alignment Arrow pointing cleanly at 3 o'clock toward active lyric!
    nvgBeginPath(vg);
    nvgMoveTo(vg, centerX + baseRadius * 0.80f, centerY);
    nvgLineTo(vg, centerX + focalAxisEndRadius, centerY);
    nvgStrokeColor(vg, colA(pAcc, 0.78f));
    nvgStrokeWidth(vg, 2.0f);
    nvgStroke(vg);

    const float arrowX = centerX + focalAxisEndRadius;
    nvgBeginPath(vg);
    nvgMoveTo(vg, arrowX, centerY - 4.5f);
    nvgLineTo(vg, arrowX + 9.0f, centerY);
    nvgLineTo(vg, arrowX, centerY + 4.5f);
    nvgClosePath(vg);
    nvgFillColor(vg, colA(pAcc, 0.86f));
    nvgFill(vg);

    // 3. Radially Arranged Curved Lyric Dial around lyricRingRadius (matches preview-pendolo.png!)
    if (doc.lines.empty()) {
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 30.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, centerX + lyricRingRadius + 16.0f, centerY, track ? track->title.c_str() : "FoliaNX · 摆轮", nullptr);
        nvgRestore(vg);
        return;
    }

    const float degStep = 0.245f; // ~14 degrees per line around the watch dial
    for (int i = 0; i < static_cast<int>(doc.lines.size()); ++i) {
        const float rel = static_cast<float>(i) - smoothLinePos_;
        if (std::abs(rel) > 4.2f) continue;

        const float angle = rel * degStep;
        const bool isActive = (i == q.activeIndex);
        const float dist = std::abs(rel);
        const float alpha = isActive ? 1.0f : std::clamp(0.48f - dist * 0.10f, 0.10f, 0.48f);
        const float fontSize = isActive ? 40.0f : std::max(20.0f, 27.0f - dist * 2.2f);

        nvgSave(vg);
        nvgTranslate(vg, centerX, centerY);
        nvgRotate(vg, angle);
        nvgTranslate(vg, lyricRingRadius + (isActive ? 16.0f : 8.0f), 0.0f);

        if (isActive) {
            drawKaraokeLine(vg, 0.0f, 0.0f, fontSize, "sans", NVG_ALIGN_LEFT, doc.lines[i], q, true, 1.0f, pal);
            if (!doc.lines[i].translation.empty()) {
                setFontSafe(vg, "sans");
                nvgFontSize(vg, 18.0f);
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                nvgFillColor(vg, withAlpha(ui.textSecondary, 0.78f));
                nvgText(vg, 0.0f, 34.0f, truncateUtf8(doc.lines[i].translation, 32).c_str(), nullptr);
            }
        } else {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, fontSize);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textPrimary, alpha));
            nvgText(vg, 0.0f, 0.0f, truncateUtf8(doc.lines[i].text, 26).c_str(), nullptr);
        }
        nvgRestore(vg);
    }

    nvgRestore(vg);
}

// ============================================================================
// 7. Tilt — 1:1 Port of folia-major preview-tilt.png + VisualizerTilt.tsx
// ============================================================================

void LyricStageRenderer::drawTilt(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor skyCol = foliaSky(pal, 1.0f);
    const NVGcolor whiteCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.96f, 0.97f, 0.99f, 0.98f);

    // Subtle wavy kinetic motion lines drifting above center (preview-tilt.png!)
    nvgSave(vg);
    nvgTranslate(vg, w * 0.42f, h * 0.29f);
    nvgRotate(vg, -0.14f);
    nvgStrokeColor(vg, pal.isDaylight ? nvgRGBA(15, 23, 42, 42) : nvgRGBA(255, 255, 255, 34));
    nvgStrokeWidth(vg, 1.3f);
    for (int k = 0; k < 3; ++k) {
        nvgBeginPath(vg);
        const float ox = static_cast<float>(k) * 18.0f;
        for (int s = 0; s <= 18; ++s) {
            const float t = static_cast<float>(s) / 18.0f;
            const float x = ox + std::sin(t * kTwoPi * 1.4f + timeSec * 1.6f + k) * 4.5f;
            const float y = (t - 0.5f) * 90.0f;
            if (s == 0) nvgMoveTo(vg, x, y);
            else nvgLineTo(vg, x, y);
        }
        nvgStroke(vg);
    }
    nvgRestore(vg);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 56.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, whiteCol);
        nvgText(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "FoliaNX · 倾城", nullptr);
        nvgRestore(vg);
        return;
    }

    const std::uint32_t lineSeed = static_cast<std::uint32_t>(q.activeIndex * 419 + 23);
    const float fontPx = 68.0f;
    auto allGlyphs = buildTimedGlyphs(vg, doc, q.activeIndex, fontPx, "sans");

    // Split into 2 dramatic phrases (or 3 if very long, 1 if tiny) — matches VisualizerTilt determineLineCount
    int targetLines = 2;
    if (allGlyphs.size() <= 3) targetLines = 1;
    else if (allGlyphs.size() >= 14) targetLines = 3;
    auto rows = splitGlyphsIntoChunks(allGlyphs, targetLines, lineSeed);
    if (rows.empty()) {
        nvgRestore(vg);
        return;
    }

    // Highlight the bottom (or seeded) row in vibrant italic sky-blue (exact preview-tilt.png!)
    const int tiltRowIdx = (rows.size() == 1) ? 0 : static_cast<int>(rows.size()) - 1;
    const float rowStride = 94.0f;
    const float startY = h * 0.45f - static_cast<float>(rows.size() - 1) * rowStride * 0.5f;

    setFontSafe(vg, "sans");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        const auto& row = rows[r];
        if (row.empty()) continue;

        const double rowStart = row.front().startSec;
        if (curSec < rowStart - 0.14) continue;
        const float rowEnter = easeOutCubic(static_cast<float>(curSec - (rowStart - 0.14)) / 0.30f);

        const bool isTilt = (r == tiltRowIdx);
        float rowScale = 1.0f;
        float rowW = 0.0f;
        for (const auto& tg : row) rowW += tg.advance * (isTilt ? 1.10f : 1.02f);
        if (rowW > w * 0.82f && rowW > 1.0f) {
            rowScale = (w * 0.82f) / rowW;
            rowW = w * 0.82f;
        }

        const float cy = startY + static_cast<float>(r) * rowStride + (1.0f - rowEnter) * 18.0f;
        float gx = (w - rowW) * 0.5f;

        for (int gi = 0; gi < static_cast<int>(row.size()); ++gi) {
            const auto& tg = row[gi];
            const float adv = tg.advance * (isTilt ? 1.10f : 1.02f) * rowScale;
            const float cx = gx + adv * 0.5f;
            gx += adv;
            if (tg.isSpace) continue;

            // Exact getCharPulseIntensity from VisualizerTilt.tsx
            const double rawDur = std::max(tg.endSec - tg.startSec, 0.08);
            const double dur = std::clamp(rawDur, 0.20, 0.90);
            const double elapsed = curSec - tg.startSec;
            float pulse = 0.0f;
            if (elapsed >= 0.0) {
                if (elapsed <= dur) {
                    pulse = static_cast<float>(std::sin((elapsed / dur) * kPi));
                } else {
                    pulse = 0.25f * static_cast<float>(std::min(1.0, (elapsed - dur) / (dur * 1.2)));
                }
            }

            // Tilt row has alternating up-down vertical stagger + italic skew (-0.23 rad) + luminous sky blue!
            const float altY = isTilt ? (((gi % 2 == 0) ? -7.5f : 7.5f) - pulse * 5.0f) : (-pulse * 3.5f);
            const float charScale = rowScale * (1.0f + pulse * 0.08f);

            nvgSave(vg);
            nvgTranslate(vg, cx, cy + altY);
            if (isTilt) nvgSkewX(vg, -0.23f);
            nvgScale(vg, charScale, charScale);
            nvgFontSize(vg, fontPx);
            const NVGcolor coreCol = isTilt
                ? nvgRGBAf(skyCol.r, skyCol.g, skyCol.b, rowEnter)
                : nvgRGBAf(whiteCol.r, whiteCol.g, whiteCol.b, rowEnter);
            const float glowMul = pal.isDaylight ? 0.55f : 1.0f;
            drawBloomingGlyph(vg, 0.0f, 0.0f, tg.ch.c_str(), coreCol, isTilt ? skyCol : ui.accent, pulse * (isTilt ? 0.65f : 0.30f) * glowMul, fontPx);
            nvgRestore(vg);
        }
    }

    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 8. Cappella — 1:1 Port of folia-major preview-cappella.jpg + CappellaMessageRow.tsx
// ============================================================================

void LyricStageRenderer::drawCappella(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float /*timeSec*/,
    int coverHandle,
    const std::optional<Track>& track,
    FoliaAppController& app) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor bubbleSky = pal.isDaylight
        ? mixNvg(nvgRGBAf(0.14f, 0.46f, 0.88f, 1.0f), ui.accent, 0.25f)
        : mixNvg(nvgRGBAf(0.42f, 0.76f, 0.90f, 1.0f), toNvg(pal.accent, 1.0f), 0.22f);
    const NVGcolor bubblePassed = pal.isDaylight
        ? nvgRGBA(255, 255, 255, 228)
        : mixNvg(nvgRGBAf(0.46f, 0.66f, 0.76f, 1.0f), toNvg(pal.orbHighlight, 1.0f), 0.18f);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 34.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "FoliaNX · 清唱", nullptr);
        nvgRestore(vg);
        return;
    }

    // Grab user's real avatar for the right-side duet speaker if logged in!
    const auto activeAcc = app.activeOnlineAccount();
    const int userAvatarHandle = (activeAcc.loggedIn && !activeAcc.avatarUrl.empty())
        ? app.lookupOrRequestCover(activeAcc.avatarUrl)
        : 0;

    nvgIntersectScissor(vg, 24.0f, 68.0f, w - 48.0f, h - 166.0f);

    // Show the last 4 messages (active bubble anchored near lower-middle, sliding smoothly upward)
    const int startIdx = std::max(0, q.activeIndex - 3);
    const float rowStride = 114.0f;
    const float activeBaseY = h * 0.66f;
    const float slideEase = easeOutCubic(lineEnterTimer_ / 0.34f);

    for (int idx = startIdx; idx <= q.activeIndex; ++idx) {
        const auto& ln = doc.lines[idx];
        const bool isActive = (idx == q.activeIndex);
        const bool isRight = ln.isDuetRight ? true : ((idx % 2) == 1);
        const int age = q.activeIndex - idx; // 0 = newest active at bottom, 3 = oldest near top
        const float y = activeBaseY - (static_cast<float>(age) - (1.0f - slideEase)) * rowStride;
        const float rowAlpha = isActive ? slideEase : std::clamp(0.92f - static_cast<float>(age) * 0.18f, 0.28f, 0.92f);

        // Progressive typing reveal on active bubble (matches CappellaMessageRow.tsx)
        std::string displayText = ln.text;
        if (isActive) {
            const double lineEnd = resolveLineEndSec(doc, idx);
            const double dur = std::max(0.35, (lineEnd - ln.startSec) * 0.72);
            const float prog = static_cast<float>(std::clamp((curSec - ln.startSec) / dur, 0.08, 1.0));
            auto chars = splitUtf8Chars(ln.text);
            const std::size_t vis = std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(static_cast<float>(chars.size()) * prog)));
            displayText.clear();
            for (std::size_t k = 0; k < std::min(vis, chars.size()); ++k) displayText += chars[k];
        }

        const float fontPx = isActive ? 25.0f : 22.0f;
        setFontSafe(vg, "sans");
        nvgFontSize(vg, fontPx);
        const float textW = std::min(w * 0.56f, nvgTextBounds(vg, 0.0f, 0.0f, displayText.c_str(), nullptr, nullptr));
        const bool hasTrans = !ln.translation.empty();
        float transW = 0.0f;
        if (hasTrans) {
            nvgFontSize(vg, 14.5f);
            transW = std::min(w * 0.56f, nvgTextBounds(vg, 0.0f, 0.0f, truncateUtf8(ln.translation, 34).c_str(), nullptr, nullptr));
        }
        const float bubbleW = std::max(120.0f, std::max(textW, transW) + 52.0f);
        const float bubbleH = hasTrans ? 76.0f : 58.0f;
        const float avatarR = 23.0f;
        const float marginX = 56.0f;

        const float avatarCx = isRight ? (w - marginX - avatarR) : (marginX + avatarR);
        const float bubbleX = isRight ? (avatarCx - avatarR - 16.0f - bubbleW) : (avatarCx + avatarR + 16.0f);
        const float bubbleY = y - bubbleH * 0.5f;

        nvgSave(vg);
        nvgGlobalAlpha(vg, std::clamp(rowAlpha * stageLayerAlpha_, 0.0f, 1.0f));

        // Soft outer glow/elevation on bubble
        if (isActive || ui.isDaylight) {
            NVGpaint bgGlow = isActive
                ? nvgBoxGradient(
                    vg, bubbleX, bubbleY + (ui.isDaylight ? 4.0f : 0.0f), bubbleW, bubbleH, bubbleH * 0.5f, 22.0f,
                    nvgRGBAf(bubbleSky.r, bubbleSky.g, bubbleSky.b, ui.isDaylight ? 0.28f : 0.34f),
                    nvgRGBAf(bubbleSky.r, bubbleSky.g, bubbleSky.b, 0.0f))
                : nvgBoxGradient(
                    vg, bubbleX, bubbleY + 3.0f, bubbleW, bubbleH, bubbleH * 0.5f, 16.0f,
                    nvgRGBA(15, 23, 42, 24), nvgRGBA(15, 23, 42, 0));
            nvgBeginPath(vg);
            nvgRect(vg, bubbleX - 24.0f, bubbleY - 24.0f, bubbleW + 48.0f, bubbleH + 48.0f);
            nvgFillPaint(vg, bgGlow);
            nvgFill(vg);
        }

        // Speech bubble pill (matches preview-cappella.jpg rounded capsule with asymmetric inner corner!)
        nvgBeginPath(vg);
        nvgRoundedRectVarying(
            vg, bubbleX, bubbleY, bubbleW, bubbleH,
            26.0f, 26.0f,
            isRight ? 8.0f : 26.0f,
            isRight ? 26.0f : 8.0f);
        nvgFillColor(vg, isActive ? bubbleSky : bubblePassed);
        nvgFill(vg);
        if (ui.isDaylight && !isActive) {
            nvgStrokeColor(vg, ui.border);
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);
        }

        // Bubble text: crisp white on Daylight active cobalt bubble, deep ink on Daylight pearl bubble
        const NVGcolor inkCol = ui.isDaylight
            ? (isActive ? nvgRGBA(255, 255, 255, 250) : ui.textPrimary)
            : (isRight ? nvgRGBA(16, 24, 38, 242) : nvgRGBA(246, 250, 255, 245));
        setFontSafe(vg, "sans");
        nvgFontSize(vg, fontPx);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, inkCol);
        nvgText(vg, bubbleX + 26.0f, hasTrans ? (bubbleY + 28.0f) : (bubbleY + bubbleH * 0.5f),
                truncateUtf8(displayText, 28).c_str(), nullptr);

        if (hasTrans) {
            nvgFontSize(vg, 14.5f);
            nvgFillColor(vg, nvgRGBAf(inkCol.r, inkCol.g, inkCol.b, 0.78f));
            nvgText(vg, bubbleX + 26.0f, bubbleY + 54.0f, truncateUtf8(ln.translation, 34).c_str(), nullptr);
        }

        // Timestamp tucked beside the inner side of the bubble (preview-cappella.jpg `2:38`, `2:45`!)
        nvgFontSize(vg, 13.0f);
        nvgTextAlign(vg, isRight ? (NVG_ALIGN_RIGHT | NVG_ALIGN_BOTTOM) : (NVG_ALIGN_LEFT | NVG_ALIGN_BOTTOM));
        nvgFillColor(vg, withAlpha(ui.textSecondary, 0.80f));
        nvgText(vg, isRight ? (bubbleX - 12.0f) : (bubbleX + bubbleW + 12.0f), bubbleY + bubbleH - 4.0f,
                fmtShortTime(ln.startSec).c_str(), nullptr);

        // Circular avatar beside bubble (right = user avatar or cover; left = album cover)
        const int avTex = (isRight && userAvatarHandle > 0) ? userAvatarHandle : coverHandle;
        nvgBeginPath(vg);
        nvgCircle(vg, avatarCx, bubbleY + bubbleH - avatarR, avatarR);
        if (avTex > 0) {
            nvgFillPaint(vg, nvgImagePattern(
                vg, avatarCx - avatarR, bubbleY + bubbleH - avatarR * 2.0f,
                avatarR * 2.0f, avatarR * 2.0f, 0.0f, avTex, 1.0f));
        } else {
            nvgFillColor(vg, isRight ? ui.accent : toNvg(pal.orbPrimary, 0.85f));
        }
        nvgFill(vg);
        nvgStrokeColor(vg, ui.isDaylight ? ui.avatarRing : nvgRGBA(255, 255, 255, 60));
        nvgStrokeWidth(vg, ui.isDaylight ? 1.8f : 1.2f);
        nvgStroke(vg);

        nvgRestore(vg);
    }

    nvgRestore(vg);
}

// ============================================================================
// Spectrum Ribbon & Folia Stage Bottom Capsule + Touch Hit Testing
// ============================================================================

void LyricStageRenderer::drawSpectrumRibbon(
    NVGcontext* vg,
    float x,
    float y,
    float w,
    float h,
    const AudioBands& bands,
    const ThemePalette& pal,
    float alpha) {
    const auto ui = makeUiTokens(pal);
    const std::size_t n = AudioBands::kSpectrumBins;
    const float gap = 4.0f;
    const float barW = std::max(2.0f, (w - gap * static_cast<float>(n - 1)) / static_cast<float>(n));
    for (std::size_t i = 0; i < n; ++i) {
        float bh = std::max(3.0f, bands.bins[i] * h);
        float bx = x + static_cast<float>(i) * (barW + gap);
        float by = y + (h - bh);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, bx, by, barW, bh, barW * 0.5f);
        nvgFillColor(vg, withAlpha(ui.accent, alpha * (0.45f + bands.bins[i] * 0.55f)));
        nvgFill(vg);
    }
}

void LyricStageRenderer::drawBottomCapsule(NVGcontext* vg, float w, float h, FoliaAppController& app, float chromeAlpha) {
    if (chromeAlpha <= 0.02f) return;

    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto track = app.currentTrack();
    const double cur = app.playbackPositionSec();
    const double dur = std::max(1.0, app.playbackDurationSec());
    const float ratio = static_cast<float>(std::clamp(cur / dur, 0.0, 1.0));

    // Folia compact glass capsule (matches preview-lumi/pat/cad bottom bar) + detached circular PanelHandle
    const float handleR = 24.0f;
    const float handleCx = w - 48.0f;
    const float handleCy = h - 46.0f;

    const float capH = 52.0f;
    const float capW = std::min(780.0f, w - 160.0f);
    const float capX = (w - capW - 64.0f) * 0.5f;
    const float capY = h - 72.0f;

    nvgSave(vg);
    if (ui.isDaylight) {
        NVGpaint capSh = nvgBoxGradient(vg, capX, capY + 4.0f, capW, capH, capH * 0.5f, 18.0f,
                                        nvgRGBA(15, 23, 42, static_cast<int>(30 * chromeAlpha)), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, capX - 20.0f, capY - 12.0f, capW + 40.0f, capH + 34.0f);
        nvgFillPaint(vg, capSh);
        nvgFill(vg);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, capX, capY, capW, capH, capH * 0.5f);
    nvgFillColor(vg, scaleAlpha(ui.panelBgStrong, chromeAlpha));
    nvgFill(vg);
    nvgStrokeColor(vg, scaleAlpha(ui.borderStrong, chromeAlpha));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    // Crisp circular Play/Pause button inside capsule left (dark charcoal in Daylight, white in Night)
    const float ppX = capX + 34.0f;
    const float ppY = capY + capH * 0.5f;
    nvgBeginPath(vg);
    nvgCircle(vg, ppX, ppY, 17.5f);
    nvgFillColor(vg, scaleAlpha(ui.playBtnBg, chromeAlpha));
    nvgFill(vg);

    const NVGcolor ppCol = scaleAlpha(ui.playBtnFg, chromeAlpha);
    if (app.isPlaybackPaused()) {
        nvgBeginPath(vg);
        nvgMoveTo(vg, ppX - 4.2f, ppY - 6.6f);
        nvgLineTo(vg, ppX + 6.8f, ppY);
        nvgLineTo(vg, ppX - 4.2f, ppY + 6.6f);
        nvgClosePath(vg);
        nvgFillColor(vg, ppCol);
        nvgFill(vg);
    } else {
        nvgFillColor(vg, ppCol);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, ppX - 5.2f, ppY - 6.2f, 3.6f, 12.4f, 1.4f);
        nvgFill(vg);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, ppX + 1.6f, ppY - 6.2f, 3.6f, 12.4f, 1.4f);
        nvgFill(vg);
    }

    // Track title centered above progress bar + timestamps
    const float barX = capX + 124.0f;
    const float barW = capW - 260.0f;
    const float barY = capY + 34.0f;

    setFontSafe(vg, "sans");
    if (track) {
        nvgFontSize(vg, 13.5f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, scaleAlpha(ui.textPrimary, chromeAlpha));
        std::string head = truncateUtf8(track->title, 26);
        if (!track->artist.empty()) head += " · " + truncateUtf8(track->artist, 14);
        nvgText(vg, barX + barW * 0.5f, capY + 16.0f, head.c_str(), nullptr);
    }

    nvgFontSize(vg, 12.0f);
    nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, scaleAlpha(ui.textSecondary, chromeAlpha));
    nvgText(vg, barX - 12.0f, barY + 2.0f, fmtTime(cur).c_str(), nullptr);

    nvgBeginPath(vg);
    nvgRoundedRect(vg, barX, barY, barW, 4.5f, 2.25f);
    nvgFillColor(vg, scaleAlpha(ui.trackBg, chromeAlpha));
    nvgFill(vg);

    nvgBeginPath(vg);
    nvgRoundedRect(vg, barX, barY, barW * ratio, 4.5f, 2.25f);
    nvgFillColor(vg, scaleAlpha(ui.trackFill, chromeAlpha));
    nvgFill(vg);

    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, scaleAlpha(ui.textSecondary, chromeAlpha));
    nvgText(vg, barX + barW + 12.0f, barY + 2.0f, fmtTime(dur).c_str(), nullptr);

    // Quality badge inside capsule right
    auto stream = app.currentStreamSnapshot();
    nvgFontSize(vg, 12.5f);
    nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, withAlpha(ui.accent, 0.96f * chromeAlpha));
    nvgText(vg, capX + capW - 20.0f, capY + capH * 0.5f, audioQualityLabel(stream.actualQuality), nullptr);

    // Circular Folia PanelHandle button (opens UnifiedPanel)
    if (ui.isDaylight) {
        NVGpaint hSh = nvgRadialGradient(vg, handleCx, handleCy + 2.0f, handleR * 0.5f, handleR + 12.0f,
                                         nvgRGBA(15, 23, 42, static_cast<int>(30 * chromeAlpha)), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgCircle(vg, handleCx, handleCy + 2.0f, handleR + 12.0f);
        nvgFillPaint(vg, hSh);
        nvgFill(vg);
    }
    nvgBeginPath(vg);
    nvgCircle(vg, handleCx, handleCy, handleR);
    nvgFillColor(vg, app.isPanelOpen() ? withAlpha(ui.accent, 0.94f * chromeAlpha) : scaleAlpha(ui.panelBgStrong, chromeAlpha));
    nvgFill(vg);
    nvgStrokeColor(vg, scaleAlpha(ui.borderStrong, chromeAlpha));
    nvgStrokeWidth(vg, 1.2f);
    nvgStroke(vg);

    nvgFontSize(vg, 16.0f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, app.isPanelOpen() ? nvgRGBA(255, 255, 255, static_cast<int>(248 * chromeAlpha)) : scaleAlpha(ui.handleFg, chromeAlpha));
    nvgText(vg, handleCx, handleCy, app.isPanelOpen() ? "×" : "Y", nullptr);
    nvgRestore(vg);
}

bool LyricStageRenderer::hitTestPanelHandle(float px, float py, float width, float height) const {
    float dx = px - (width - 48.0f);
    float dy = py - (height - 46.0f);
    return (dx * dx + dy * dy) <= (32.0f * 32.0f);
}

bool LyricStageRenderer::hitTestBackButton(float px, float py) const {
    return px >= 20.0f && px <= 156.0f && py >= 16.0f && py <= 68.0f;
}

bool LyricStageRenderer::hitTestPlayPause(float px, float py, float width, float height) const {
    const float capW = std::min(780.0f, width - 160.0f);
    const float capX = (width - capW - 64.0f) * 0.5f;
    const float capY = height - 72.0f;
    return px >= capX && px <= capX + 76.0f && py >= capY - 8.0f && py <= capY + 60.0f;
}

bool LyricStageRenderer::hitTestProgressBar(float px, float py, float width, float height, double& outRatio) const {
    const float capW = std::min(780.0f, width - 160.0f);
    const float capX = (width - capW - 64.0f) * 0.5f;
    const float capY = height - 72.0f;
    const float barX = capX + 124.0f;
    const float barW = capW - 260.0f;
    if (px >= barX - 8.0f && px <= barX + barW + 8.0f && py >= capY && py <= capY + 60.0f) {
        outRatio = std::clamp(static_cast<double>((px - barX) / std::max(1.0f, barW)), 0.0, 1.0);
        return true;
    }
    return false;
}

} // namespace folia::app
